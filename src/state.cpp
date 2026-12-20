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
#include <type_traits>
#include <utility>
#include <vector>

#include <QChar>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QRandomGenerator>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringView>
#include <QTime>
#include <QUndoStack>
#include <QtGlobal>

#include "commands.h"
#include "core/animation.h"
#include "core/assetoptimizer.h"
#include "core/clipboardcodec.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "stateexport.h"
#include "stateimport.h"

namespace {

enum class ImportedFileType {
    kVChar64,
    kPrg,
    kRaw,
    kCtm,
};

struct StartupBanner {
    const char* text;
    size_t length;
};

constexpr std::array<QLatin1String, 10> kFeatureSuffixes = {
    QLatin1String("-charset"),
    QLatin1String("-map"),
    QLatin1String("-colors"),
    QLatin1String("-char-colors"),
    QLatin1String("-tiles"),
    QLatin1String("-screen-colors"),
    QLatin1String("-kerning"),
    QLatin1String("-materials"),
    QLatin1String("-tile-tags"),
    QLatin1String("-entities"),
};

constexpr std::array<uint8_t, 8> kMulticolorMasks = {
    192U, 192U, 48U, 48U, 12U, 12U, 3U, 3U
};

constexpr std::array<QPoint, 4> kFloodFillNeighbors = {
    QPoint { -1, 0 },
    QPoint { 1, 0 },
    QPoint { 0, -1 },
    QPoint { 0, 1 },
};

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

// Returns the row-major flat buffer index for `(x, y)` in a map of width
// `map_width`.
[[nodiscard]] size_t MapLinearIndex(int x, int y, int map_width) noexcept
{
    return static_cast<size_t>(y) * static_cast<size_t>(map_width) + static_cast<size_t>(x);
}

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

// Packs two 4-bit VIC-II Screen RAM nibbles into `(vmx_hi << 4) | vmx_lo`.
[[nodiscard]] uint8_t PackScreenColor(int vmx_hi, int vmx_lo) noexcept
{
    return static_cast<uint8_t>(
        ((static_cast<unsigned int>(vmx_hi) & 0x0FU) << 4U)
        | (static_cast<unsigned int>(vmx_lo) & 0x0FU));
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

// Converts a byte-count Result into a void Result, preserving any error detail.
[[nodiscard]] vchar64::Result<void> ToVoidResult(const vchar64::Result<qint64>& byte_result)
{
    if (!byte_result.isOk()) {
        return vchar64::Result<void>::err(byte_result.error().code, byte_result.error().detail);
    }
    return vchar64::Result<void>::ok();
}

// Returns `filename` with "-charset", "-map", "-colors", "-char-colors", or
// zero-padded "-map01".."-map255" / "-char-colors01".."-char-colors255" inserted
// before the file extension. Preserves multi-dot stems, "/" root paths,
// extensionless files inside dotted directories, and non-map trailing digits
// (e.g., "level01") or "-char" stems (e.g., "my-char.raw").
[[nodiscard]] QString BuildSuffixedFilename(
    const QString& filename,
    State::ExportFeature suffix,
    int map_index,
    int map_count)
{
    const QFileInfo info(filename);
    const QString extension = info.suffix();
    const QString directory_path = info.path();
    QString base_name = State::stripExportSuffix(info.completeBaseName());

    if (suffix == State::EXPORT_FEATURE_CHARSET) {
        base_name.append(kFeatureSuffixes[0]);
    } else if (suffix == State::EXPORT_FEATURE_MAP) {
        base_name.append(kFeatureSuffixes[1]);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_CHAR_COLORS) {
        base_name.append(kFeatureSuffixes[3]);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_SCREEN_COLORS) {
        base_name.append(kFeatureSuffixes[5]);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_TILES) {
        base_name.append(kFeatureSuffixes[4]);
    } else if (suffix == State::EXPORT_FEATURE_KERNING) {
        base_name.append(kFeatureSuffixes[6]);
    } else if (suffix == State::EXPORT_FEATURE_CHAR_MATERIALS) {
        base_name.append(kFeatureSuffixes[7]);
    } else if (suffix == State::EXPORT_FEATURE_TILE_TAGS) {
        base_name.append(kFeatureSuffixes[8]);
    } else if (suffix == State::EXPORT_FEATURE_ENTITIES) {
        base_name.append(kFeatureSuffixes[9]);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else {
        base_name.append(kFeatureSuffixes[2]);
    }

    QString prefix;
    if (directory_path == QStringLiteral("/")) {
        prefix = QStringLiteral("/");
    } else if (directory_path == QStringLiteral(".")
        && !filename.startsWith(QStringLiteral("./"))
        && !filename.startsWith(QStringLiteral(".\\"))) {
        prefix = QString();
    } else {
        prefix = directory_path + QLatin1Char('/');
    }

    if (extension.isEmpty()) {
        return prefix + base_name;
    }
    return prefix + base_name + QLatin1Char('.') + extension;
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
        const QSize old_size = (i < old_sizes.size() && old_sizes[i].isValid())
            ? old_sizes[i]
            : fallback_old_size;
        ResizeSinglePlane(planes[i], old_size, new_size, fill_value);
    }
}

// Writes one pixel (1 bit in Hi-Res/ECM, 2-bit pair in Multicolor) for `position`
// inside `tile_index`, resolving the sub-character via `state.getTileCharIndex()`.
// Returns true if `charset` changed.
bool WriteTilePixelPen(
    const State& state,
    State::CharsetBuffer& charset,
    int tile_index,
    const QPoint& position,
    int pen,
    bool is_extended_color_mode) noexcept
{
    const int pixel_x = position.x();
    const int pixel_y = position.y();
    const State::TileProperties tile_properties = state.tileProperties();
    const int max_pixel_x = tile_properties.size.width() * 8;
    const int max_pixel_y = tile_properties.size.height() * 8;
    if (pixel_x < 0 || pixel_x >= max_pixel_x || pixel_y < 0 || pixel_y >= max_pixel_y) {
        return false;
    }

    const int bit_index = (pixel_x % 8) + (pixel_y % 8) * 8;
    const int char_index = state.getTileCharIndex(tile_index, pixel_x / 8, pixel_y / 8);
    if (char_index < 0 || char_index >= state.activeCharCount()) {
        return false;
    }

    const bool is_multicolor = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        ? state.shouldBeDisplayedInMulticolorForChar(char_index)
        : state.shouldBeDisplayedInMulticolor2(tile_index);
    const int physical_char_index = is_extended_color_mode
        ? static_cast<int>(static_cast<unsigned int>(char_index) & 0x3FU)
        : char_index;
    const size_t byte_index = static_cast<size_t>(physical_char_index) * 8U
        + static_cast<size_t>(bit_index / 8);
    if (byte_index >= charset.size()) {
        return false;
    }
    const unsigned int bit_in_row = static_cast<unsigned int>(bit_index % 8);

    uint8_t and_mask = 0U;
    uint8_t or_mask = 0U;
    if (!is_multicolor) {
        const unsigned int shift = 7U - bit_in_row;
        // In 1bpp modes (Hi-Res, ECM, and Bitmap Hi-Res), PEN_FOREGROUND sets bit 1;
        // in Bitmap Hi-Res, PEN_MULTICOLOR1 (VmxHi) also sets bit 1.
        const bool is_foreground_bit = (pen == State::PEN_FOREGROUND)
            || (state.isBitmapHiResMode() && pen == State::PEN_MULTICOLOR1);
        const unsigned int bit_value = is_foreground_bit ? 1U : 0U;
        and_mask = static_cast<uint8_t>(1U << shift);
        or_mask = static_cast<uint8_t>(bit_value << shift);
    } else {
        const unsigned int shift = (7U - bit_in_row) & 0xFEU;
        and_mask = kMulticolorMasks[bit_in_row];
        or_mask = static_cast<uint8_t>((static_cast<unsigned int>(pen) & 0x03U) << shift);
    }

    uint8_t updated = static_cast<uint8_t>(charset[byte_index] & static_cast<uint8_t>(~and_mask));
    updated = static_cast<uint8_t>(updated | or_mask);
    if (updated == charset[byte_index]) {
        return false;
    }

    charset[byte_index] = updated;
    return true;
}

// Clamps all map cells across `maps` that exceed `max_tiles - 1`. Returns true
// if at least one cell changed.
[[nodiscard]] bool ClampMapsToMaxTiles(std::vector<State::MapBuffer>& maps, int max_tiles) noexcept
{
    const uint16_t max_valid_tile = static_cast<uint16_t>(std::max(1, max_tiles) - 1);
    bool any_clamped = false;
    for (State::MapBuffer& map_buffer : maps) {
        for (uint16_t& cell : map_buffer) {
            if (cell > max_valid_tile) {
                cell = max_valid_tile;
                any_clamped = true;
            }
        }
    }
    return any_clamped;
}

// Returns the flat element index inside `_tileTable` for
// `(tile_index, sub_x, sub_y)`.
[[nodiscard]] size_t TileTableOffset(
    int tile_index,
    int sub_x,
    int sub_y,
    int tile_width,
    int tile_height) noexcept
{
    return (static_cast<size_t>(tile_index) * static_cast<size_t>(tile_height)
               + static_cast<size_t>(sub_y))
        * static_cast<size_t>(tile_width)
        + static_cast<size_t>(sub_x);
}

// Clamps every TerrainSet in `terrain_sets` to `[0, max_tiles - 1]`. Returns
// true if any TerrainSet changed.
[[nodiscard]] bool ClampTerrainSetsToMaxTiles(
    std::vector<vchar64::TerrainSet>& terrain_sets,
    int max_tiles)
{
    bool changed = false;
    for (vchar64::TerrainSet& terrain_set : terrain_sets) {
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

// Returns true if swapping `pen_a` and `pen_b` across `char_indices` (using
// `source_tile_index` when tile-scoped) will mutate at least one byte in `state`.
[[nodiscard]] bool WouldCharsSwapPensModify(
    const State& state,
    const std::vector<int>& char_indices,
    int pen_a,
    int pen_b,
    int source_tile_index) noexcept
{
    if (char_indices.empty() || pen_a == pen_b
        || pen_a < 0 || pen_a >= State::PEN_MAX || pen_b < 0 || pen_b >= State::PEN_MAX) {
        return false;
    }
    const int char_limit = state.activeCharCount();
    const State::CharsetBuffer& charset = state.charset();
    const unsigned int multicolor_a = static_cast<unsigned int>(pen_a) & 0x03U;
    const unsigned int multicolor_b = static_cast<unsigned int>(pen_b) & 0x03U;
    const bool a_is_fg1 = (pen_a == State::PEN_FOREGROUND)
        || (state.isBitmapHiResMode() && pen_a == State::PEN_MULTICOLOR1);
    const bool b_is_fg1 = (pen_b == State::PEN_FOREGROUND)
        || (state.isBitmapHiResMode() && pen_b == State::PEN_MULTICOLOR1);

    for (const int raw_char : char_indices) {
        if (raw_char < 0 || raw_char >= char_limit) {
            continue;
        }
        const int physical_char = state.effectiveCharIndex(raw_char);
        if (physical_char < 0 || physical_char >= char_limit) {
            continue;
        }
        const bool is_multicolor = (source_tile_index >= 0
                                       && state.getForegroundColorMode() != State::FOREGROUND_COLOR_PER_CHAR_DEF)
            ? state.shouldBeDisplayedInMulticolor2(source_tile_index)
            : state.shouldBeDisplayedInMulticolorForChar(raw_char);
        if (!is_multicolor) {
            if (a_is_fg1 != b_is_fg1) {
                return true;
            }
            continue;
        }
        const size_t base = static_cast<size_t>(physical_char) * 8U;
        for (size_t row = 0U; row < 8U; ++row) {
            const uint8_t src = charset[base + row];
            for (unsigned int shift = 0U; shift < 8U; shift += 2U) {
                const unsigned int bits = (static_cast<unsigned int>(src) >> shift) & 0x03U;
                if (bits == multicolor_a || bits == multicolor_b) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Drops tile animations whose `sourceTile >= max_tiles` and prunes out-of-range
// animation frames (dropping an animation if all of its frames become invalid).
// Returns true when `animation_set.tileAnimations` was modified.
[[nodiscard]] bool ClampTileAnimations(vchar64::AnimationSet& animation_set, int max_tiles)
{
    const int safe_max = std::max(1, max_tiles);
    std::vector<vchar64::TileAnimation> filtered;
    filtered.reserve(animation_set.tileAnimations.size());
    bool modified = false;
    for (const vchar64::TileAnimation& animation : animation_set.tileAnimations) {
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

// Drops charset cycle animations whose `charIndex >= max_chars`.
// Returns true when `animation_set.charCycles` was modified.
[[nodiscard]] bool ClampCharCycleAnimations(vchar64::AnimationSet& animation_set, int max_chars)
{
    const int safe_max = std::max(1, max_chars);
    const size_t before_size = animation_set.charCycles.size();
    animation_set.charCycles.erase(
        std::remove_if(
            animation_set.charCycles.begin(),
            animation_set.charCycles.end(),
            [safe_max](const vchar64::CharCycleAnimation& cycle) noexcept {
                return static_cast<int>(cycle.charIndex) >= safe_max;
            }),
        animation_set.charCycles.end());
    return animation_set.charCycles.size() != before_size;
}

// Remaps `animation_set.tileAnimations` after removing Arbitrary tile
// `remove_index`: drops animations whose `sourceTile == remove_index`, drops
// frames referencing `remove_index` (dropping animations that lose all frames),
// and decrements indices above `remove_index`. Returns true if modified.
[[nodiscard]] bool RemapTileAnimationsOnRemove(
    vchar64::AnimationSet& animation_set,
    int remove_index)
{
    const uint16_t deleted_tile = static_cast<uint16_t>(remove_index);
    std::vector<vchar64::TileAnimation> remapped;
    remapped.reserve(animation_set.tileAnimations.size());
    bool modified = false;
    for (const vchar64::TileAnimation& animation : animation_set.tileAnimations) {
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
    QString filtered;
    filtered.reserve(std::min<qsizetype>(name.size(), kMaxTileNameLength));
    for (const QChar ch : name) {
        const char16_t code = ch.unicode();
        if (code >= 0x20U && code <= 0x7EU) {
            filtered.append(ch);
        }
    }
    return filtered.trimmed().left(kMaxTileNameLength);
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
    _mapNames.assign(1U, QString());
    _mapSizes.assign(1U, _mapSize);
    _mapColorOverrides.assign(1U, MapColorOverride { });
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
    _flexiGrid = other._flexiGrid;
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
        _mapEntityLayers.assign(1U, vchar64::MapEntityLayer { });
        if (isBitmapMode()) {
            _screenColorMaps.assign(1U, ScreenColorMapBuffer(cell_count, kDefaultScreenColor));
        } else {
            _screenColorMaps.clear();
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
        if (isBitmapMode()) {
            if (other._screenColorMaps.size() == _maps.size()) {
                _screenColorMaps = other._screenColorMaps;
            } else {
                _screenColorMaps.clear();
                _screenColorMaps.reserve(_maps.size());
                for (const MapBuffer& map_buffer : _maps) {
                    _screenColorMaps.emplace_back(map_buffer.size(), kDefaultScreenColor);
                }
            }
        } else {
            _screenColorMaps.clear();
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
    _flexiGrid = { };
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
    _screenColorMaps.clear();
    const size_t cell_count = static_cast<size_t>(_mapSize.width())
        * static_cast<size_t>(_mapSize.height());
    _maps.resize(1U);
    _colorMaps.resize(1U);
    _mapNames.assign(1U, QString());
    _mapSizes.assign(1U, _mapSize);
    _mapColorOverrides.assign(1U, MapColorOverride { });
    _mapEntityLayers.assign(1U, vchar64::MapEntityLayer { });
    _mapIndex = 0;
    _maps[0].assign(cell_count, uint16_t { 0U });
    _colorMaps[0].assign(cell_count, TILE_COLORS_DEFAULT);
    _undoStack->clear();
}

vchar64::Result<vchar64::ImportReport> State::openFile(const QString& filename)
{
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open file '%1': %2").arg(filename, file.errorString()));
    }

    quint16 loaded_address = 0;
    ImportedFileType filetype = ImportedFileType::kRaw;

    const QFileInfo info(file);
    const QString suffix = info.suffix().toLower();

    vchar64::Result<vchar64::ImportReport> result = vchar64::Result<vchar64::ImportReport>::err(
        vchar64::ErrorCode::FileReadFailed);

    if (suffix == QStringLiteral("vchar64proj")) {
        filetype = ImportedFileType::kVChar64;
        result = StateImport::loadVChar64(*this, file);
    } else if (suffix == QStringLiteral("64c") || suffix == QStringLiteral("prg")) {
        filetype = ImportedFileType::kPrg;
        result = StateImport::loadPRG(*this, file, &loaded_address);
    } else if (suffix == QStringLiteral("ctm")) {
        filetype = ImportedFileType::kCtm;
        result = StateImport::loadCTM(*this, file);
    } else {
        filetype = ImportedFileType::kRaw;
        result = StateImport::loadRaw(*this, file);
    }

    file.close();

    if (!result.isOk()) {
        return result;
    }

    if (filetype != ImportedFileType::kVChar64) {
        _keyboardMapping = (filetype == ImportedFileType::kRaw && suffix == QStringLiteral("fnt"))
            ? KEYBOARD_MAPPING_ATARI8
            : KEYBOARD_MAPPING_C64;
    }

    // Built-in Qt resource files (":/...") do not bind save/export paths.
    if (!filename.startsWith(QLatin1Char(':'))) {
        _loadedFilename = filename;
        _savedFilename.clear();
        _exportedFilename.clear();

        if (filetype == ImportedFileType::kVChar64) {
            _savedFilename = filename;
        } else if (filetype == ImportedFileType::kRaw || filetype == ImportedFileType::kPrg) {
            _exportedFilename = filename;
            _exportProperties.features = EXPORT_FEATURE_CHARSET;
            if (filetype == ImportedFileType::kPrg) {
                _exportProperties.addresses[0] = loaded_address;
                _exportProperties.format = EXPORT_FORMAT_PRG;
            } else {
                _exportProperties.format = EXPORT_FORMAT_RAW;
            }
        }
    }

    _undoStack->clear();
    return result;
}

vchar64::Result<void> State::saveProject(const QString& filename)
{
    if (_undoStack->isClean() && _savedFilename == filename && QFileInfo::exists(filename)) {
        return vchar64::Result<void>::ok();
    }

    const vchar64::Result<void> save_result = ToVoidResult(StateExport::saveVChar64(*this, filename));
    if (!save_result.isOk()) {
        return save_result;
    }

    _loadedFilename = filename;
    _savedFilename = filename;
    _undoStack->setClean();
    emit contentsChanged();
    return vchar64::Result<void>::ok();
}

vchar64::Result<void> State::exportRaw(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_RAW);
}

vchar64::Result<void> State::exportPRG(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_PRG);
}

vchar64::Result<void> State::exportAsm(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_ASM);
}

vchar64::Result<void> State::exportC(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_C);
}

vchar64::Result<void> State::exportPNG(
    const QString& filename,
    bool export_tileset,
    bool export_map,
    bool transparent_background,
    bool export_all_maps)
{
    if (!export_tileset && !export_map) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("No PNG export target selected"));
    }

    if (export_tileset) {
        const QImage tileset_image = DocumentImageRenderer::renderTileset(*this, transparent_background);
        const vchar64::Result<void> status = ToVoidResult(StateExport::savePNG(
            filenameFixSuffix(filename, EXPORT_FEATURE_CHARSET),
            tileset_image));
        if (!status.isOk()) {
            return status;
        }
    }

    if (export_map) {
        // Export a single "-map.png" for single-map projects or when exporting only
        // the active map; otherwise write one zero-padded "-mapNN.png" per map.
        const int map_count = getMapCount();
        if (!export_all_maps || map_count <= 1) {
            const QImage map_image = DocumentImageRenderer::renderMap(*this, _mapIndex, transparent_background);
            const vchar64::Result<void> status = ToVoidResult(StateExport::savePNG(
                filenameFixSuffix(filename, EXPORT_FEATURE_MAP),
                map_image));
            if (!status.isOk()) {
                return status;
            }
        } else {
            for (int map_index = 0; map_index < map_count; ++map_index) {
                const QImage map_image = DocumentImageRenderer::renderMap(*this, map_index, transparent_background);
                const vchar64::Result<void> status = ToVoidResult(StateExport::savePNG(
                    mapFilenameFixSuffix(filename, map_index, map_count),
                    map_image));
                if (!status.isOk()) {
                    return status;
                }
            }
        }
    }

    return vchar64::Result<void>::ok();
}

vchar64::Result<void> State::export_()
{
    if (_exportedFilename.isEmpty()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("No export filename configured"));
    }

    switch (_exportProperties.format) {
    case EXPORT_FORMAT_RAW:
        return exportRaw(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_PRG:
        return exportPRG(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_ASM:
        return exportAsm(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_C:
        return exportC(_exportedFilename, _exportProperties);
    }

    return vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        QStringLiteral("Unknown export format"));
}

size_t State::exportTilesByteCount() const noexcept
{
    const size_t element_size = (activeCharCount() > 256) ? 2U : 1U;
    if (isArbitraryTileLayout()) {
        return _tileTable.size() * element_size;
    }
    const size_t tile_width = static_cast<size_t>(std::max(1, _tileProperties.size.width()));
    const size_t tile_height = static_cast<size_t>(std::max(1, _tileProperties.size.height()));
    const size_t num_tiles = static_cast<size_t>(std::max(1, maxTiles()));
    return num_tiles * tile_width * tile_height * element_size;
}

size_t State::exportScreenColorsByteCount() const noexcept
{
    if (!isBitmapMode()) {
        return 0U;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR && !_screenColorMaps.empty()) {
        const ScreenColorMapBuffer* active_screen_map = screenColorMapAt(_mapIndex);
        return (active_screen_map != nullptr) ? active_screen_map->size() : 0U;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        return static_cast<size_t>(activeCharCount());
    }
    return exportTileColorsByteCount();
}

size_t State::exportKerningByteCount() const
{
    if (!hasFontKerning()) {
        return 0U;
    }
    vchar64::FontKerningTable normalized = _fontKerning;
    const int glyph_count = static_cast<int>(
        std::min<size_t>(normalized.glyphs.size(), static_cast<size_t>(kMaxBitmapTiles)));
    normalized.normalize(glyph_count, _tileProperties.size.width() * 8);
    if (!normalized.enabled || normalized.glyphs.empty()) {
        return 0U;
    }
    return vchar64::serializeKerningBinary(
        normalized,
        _tileProperties.size.width(),
        _tileProperties.size.height())
        .size();
}

QString State::filenameFixSuffix(const QString& filename, ExportFeature suffix)
{
    return BuildSuffixedFilename(filename, suffix, -1, 1);
}

QString State::mapFilenameFixSuffix(
    const QString& filename,
    int map_index,
    int map_count,
    ExportFeature suffix)
{
    const int safe_index = (map_count > 1)
        ? std::clamp(map_index, 0, map_count - 1)
        : 0;
    return BuildSuffixedFilename(filename, suffix, safe_index, map_count);
}

QString State::stripExportSuffix(QString base_name)
{
    // Strip longest/numbered suffixes first ("-screen-colors\d*", "-char-colors\d*"
    // before "-colors", "-tiles", and "-map\d*") so "level-char-colors.bin" or
    // "level-screen-colors.bin" never leaves a dangling stem, while preserving
    // non-map trailing digits and user "-char" stems.
    qsizetype stem_end = base_name.size();
    while (stem_end > 0 && base_name.at(stem_end - 1).isDigit()) {
        --stem_end;
    }

    const QStringView prefix = QStringView(base_name).first(stem_end);
    if (prefix.endsWith(kFeatureSuffixes[5])) {
        base_name.truncate(stem_end - static_cast<qsizetype>(kFeatureSuffixes[5].size()));
    } else if (prefix.endsWith(kFeatureSuffixes[3])) {
        base_name.truncate(stem_end - static_cast<qsizetype>(kFeatureSuffixes[3].size()));
    } else if (prefix.endsWith(kFeatureSuffixes[9])) {
        base_name.truncate(stem_end - static_cast<qsizetype>(kFeatureSuffixes[9].size()));
    } else if (prefix.endsWith(kFeatureSuffixes[1])) {
        base_name.truncate(stem_end - static_cast<qsizetype>(kFeatureSuffixes[1].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[0])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[0].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[2])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[2].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[4])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[4].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[6])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[6].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[7])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[7].size()));
    } else if (base_name.endsWith(kFeatureSuffixes[8])) {
        base_name.chop(static_cast<qsizetype>(kFeatureSuffixes[8].size()));
    }
    return base_name;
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

void State::setMulticolorMode(bool enabled)
{
    const CharacterMode target = enabled ? CHARACTER_MODE_MULTICOLOR : CHARACTER_MODE_HIRES;
    if (_characterMode == target) {
        return;
    }
    _undoStack->push(new SetMulticolorModeCommand(this, enabled));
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
    normalized.normalize(maxTiles(), _tileProperties.size.width() * 8);
    if (_fontKerning == normalized) {
        return;
    }
    _undoStack->push(new SetFontKerningCommand(this, std::move(normalized)));
}

void State::setMapSize(const QSize& map_size)
{
    if (map_size == _mapSize || !canResizeMapsTo(map_size)) {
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

void State::setFlexiGrid(const FlexiGridConfig& config)
{
    FlexiGridConfig normalized = config;
    normalized.roomSize.setWidth(std::clamp(normalized.roomSize.width(), 1, kMaxMapDim));
    normalized.roomSize.setHeight(std::clamp(normalized.roomSize.height(), 1, kMaxMapDim));
    if (_flexiGrid == normalized) {
        return;
    }
    _undoStack->push(new SetFlexiGridCommand(this, normalized));
}

void State::setFlexiGridDirect(const FlexiGridConfig& config) noexcept
{
    _flexiGrid = config;
    _flexiGrid.roomSize.setWidth(std::clamp(_flexiGrid.roomSize.width(), 1, kMaxMapDim));
    _flexiGrid.roomSize.setHeight(std::clamp(_flexiGrid.roomSize.height(), 1, kMaxMapDim));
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
    if (_animationSet == animation_set) {
        return;
    }
    _undoStack->push(new SetAnimationSetCommand(this, animation_set));
}

void State::setAnimationSetDirect(const vchar64::AnimationSet& animation_set)
{
    _animationSet = animation_set;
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
    return std::clamp(raw_tile, 0, maxTiles() - 1);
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
        entityLayer(_mapIndex)));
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
    const QString& map_name)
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

    const uint16_t max_tile = static_cast<uint16_t>(std::max(0, maxTiles() - 1));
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
        normalized_name));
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
    const uint16_t replacement = static_cast<uint16_t>(std::clamp(tile_index, 0, maxTiles() - 1));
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
    const int clamped_tile = std::clamp(tile_index, 0, maxTiles() - 1);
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
    const int max_tile = std::max(0, maxTiles() - 1);
    std::vector<MapCellEdit> sanitized;
    sanitized.reserve(edits.size());
    for (MapCellEdit edit : edits) {
        if (!isValidMapCoord(edit.coord)) {
            continue;
        }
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
    const MapBuffer& map_buffer = _maps[static_cast<size_t>(resolved_map)];
    const uint16_t needle = static_cast<uint16_t>(tile_index);
    const QSize target_size = getMapSize(resolved_map);
    const int width = target_size.width();
    const int height = target_size.height();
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

int State::countTileUsagesAcrossMaps(int tile_index) const noexcept
{
    if (!isValidTileIndex(tile_index)) {
        return 0;
    }
    const uint16_t needle = static_cast<uint16_t>(tile_index);
    int total = 0;
    for (const MapBuffer& map_buffer : _maps) {
        for (const uint16_t cell : map_buffer) {
            if (cell == needle) {
                ++total;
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

    const int resolved_map = (map_index >= 0 && map_index < static_cast<int>(_maps.size()))
        ? map_index
        : std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1);
    const MapBuffer& map_buffer = _maps[static_cast<size_t>(resolved_map)];
    const QSize target_size = getMapSize(resolved_map);
    const int width = target_size.width();
    const int height = target_size.height();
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
    for (const MapBuffer& map_buffer : _maps) {
        for (const uint16_t tile_id : map_buffer) {
            if (tile_id < static_cast<uint16_t>(total_tiles) && tile_hit.test(tile_id)) {
                ++total;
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
    // holds `target_tile` (and `target_color` / `target_screen_color` when `One Per Char` is active).
    const uint16_t target_tile = static_cast<uint16_t>(std::clamp(tile_index, 0, maxTiles() - 1));
    const bool check_color = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR);
    const uint8_t target_color = static_cast<uint8_t>(getGlobalColorForPen(PEN_FOREGROUND));
    const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
    const bool check_screen_color = check_color && (active_screen_map != nullptr);
    const uint8_t target_screen_color = PackScreenColor(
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
            if (active_map[cell_index] != target_tile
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

    _undoStack->push(new FillMapRectCommand(this, clipped, static_cast<int>(target_tile)));
}

void State::mapFillRectIncremental(const QRect& region, int start_tile_index)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }
    const int clamped_start = std::clamp(start_tile_index, 0, maxTiles() - 1);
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
    const int clamped_tile = std::clamp(tile_index, 0, maxTiles() - 1);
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

    if (properties.interleaved <= 1) {
        const int area = tile_width * tile_height;
        return std::clamp(clamped_char / area, 0, max_tile_index);
    }
    const int step = std::max(1, properties.interleaved);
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
    const int max_tiles = maxTiles();
    for (vchar64::TerrainSet& set : normalized) {
        set.clampTileIndices(max_tiles);
    }
    if (_terrainSets == normalized) {
        return;
    }
    _undoStack->push(new SetTerrainSetsCommand(this, std::move(normalized)));
}

void State::setTerrainSetsDirect(const std::vector<vchar64::TerrainSet>& sets)
{
    _terrainSets = sets;
    const int max_tiles = maxTiles();
    for (vchar64::TerrainSet& set : _terrainSets) {
        set.clampTileIndices(max_tiles);
    }
}

const State::ScreenColorMapBuffer* State::screenColorMapAt(int map_index) const noexcept
{
    if (_screenColorMaps.empty()) {
        return nullptr;
    }
    const int clamped_index = std::clamp(map_index, 0, static_cast<int>(_screenColorMaps.size()) - 1);
    return &_screenColorMaps[static_cast<size_t>(clamped_index)];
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

    if (!AreValidMapBuffers(new_map_size, maps, new_color_maps, /*require_color_maps=*/false)) {
        return false;
    }
    if (!new_screen_color_maps.empty()
        && !AreValidMapBuffers(new_map_size, maps, new_screen_color_maps, /*require_color_maps=*/true)) {
        return false;
    }

    const size_t expected_cells = static_cast<size_t>(new_map_size.width())
        * static_cast<size_t>(new_map_size.height());
    if (new_color_maps.empty()) {
        new_color_maps.assign(maps.size(), ColorMapBuffer(expected_cells, TILE_COLORS_DEFAULT));
    } else {
        for (ColorMapBuffer& color_buffer : new_color_maps) {
            for (uint8_t& color_entry : color_buffer) {
                color_entry &= 0x0FU;
            }
        }
    }

    if (target_is_bitmap) {
        if (new_screen_color_maps.empty()) {
            new_screen_color_maps.assign(maps.size(), ScreenColorMapBuffer(expected_cells, kDefaultScreenColor));
        }
    } else {
        new_screen_color_maps.clear();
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

    // All validation passed; commit atomically.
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
    _mapSize = new_map_size;
    _maps = std::move(maps);
    _colorMaps = std::move(new_color_maps);
    _screenColorMaps = std::move(new_screen_color_maps);
    _mapNames.assign(_maps.size(), QString());
    _mapSizes.assign(_maps.size(), _mapSize);
    _mapColorOverrides.assign(_maps.size(), MapColorOverride { });
    _mapEntityLayers.assign(_maps.size(), vchar64::MapEntityLayer { });
    _fontKerning = { };
    _materialPalette = vchar64::MaterialPalette::makeDefault();
    _terrainSets.clear();
    _flexiGrid = { };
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
    if (maps.empty() || maps.size() > static_cast<size_t>(kMaxMaps)
        || map_sizes.size() != maps.size()) {
        return false;
    }
    if (!IsValidTileProperties(tile_properties, target_mode)) {
        return false;
    }
    uint64_t total_cells = 0ULL;
    for (size_t i = 0U; i < maps.size(); ++i) {
        const QSize current_map_size = map_sizes[i];
        if (current_map_size.width() < 1 || current_map_size.width() > kMaxMapDim
            || current_map_size.height() < 1 || current_map_size.height() > kMaxMapDim) {
            return false;
        }
        const size_t expected = static_cast<size_t>(current_map_size.width()) * static_cast<size_t>(current_map_size.height());
        if (maps[i].size() != expected) {
            return false;
        }
        if (!new_color_maps.empty() && (new_color_maps.size() != maps.size() || new_color_maps[i].size() != expected)) {
            return false;
        }
        if (!new_screen_color_maps.empty()
            && (new_screen_color_maps.size() != maps.size() || new_screen_color_maps[i].size() != expected)) {
            return false;
        }
        total_cells += static_cast<uint64_t>(expected);
        if (total_cells > static_cast<uint64_t>(kMaxTotalMapCells)) {
            return false;
        }
    }

    std::vector<MapBuffer> first_map { maps[0] };
    std::vector<ColorMapBuffer> first_color;
    if (!new_color_maps.empty()) {
        first_color.push_back(new_color_maps[0]);
    }
    std::vector<ScreenColorMapBuffer> first_screen;
    if (!new_screen_color_maps.empty()) {
        first_screen.push_back(new_screen_color_maps[0]);
    }
    if (!assignImportedBuffers(
            charset_buffer,
            tile_colors_buffer,
            map_sizes[0],
            std::move(first_map),
            std::move(first_color),
            tile_properties,
            std::move(tile_table),
            target_mode,
            std::move(tile_screen_colors),
            std::move(first_screen))) {
        return false;
    }

    const bool target_is_bitmap = (target_mode == CHARACTER_MODE_BITMAP_HIRES)
        || (target_mode == CHARACTER_MODE_BITMAP_MULTICOLOR);
    if (new_color_maps.empty()) {
        new_color_maps.reserve(maps.size());
        for (const MapBuffer& map_buffer : maps) {
            new_color_maps.emplace_back(map_buffer.size(), TILE_COLORS_DEFAULT);
        }
    } else {
        for (ColorMapBuffer& color_map : new_color_maps) {
            for (uint8_t& color_entry : color_map) {
                color_entry &= 0x0FU;
            }
        }
    }
    if (target_is_bitmap && new_screen_color_maps.empty()) {
        new_screen_color_maps.reserve(maps.size());
        for (const MapBuffer& map_buffer : maps) {
            new_screen_color_maps.emplace_back(map_buffer.size(), kDefaultScreenColor);
        }
    } else if (!target_is_bitmap) {
        new_screen_color_maps.clear();
    }

    _maps = std::move(maps);
    _colorMaps = std::move(new_color_maps);
    _screenColorMaps = std::move(new_screen_color_maps);
    _mapSizes = std::move(map_sizes);
    _mapSize = _mapSizes[0];
    _mapNames.assign(_maps.size(), QString());
    _mapColorOverrides.assign(_maps.size(), MapColorOverride { });
    _mapEntityLayers.assign(_maps.size(), vchar64::MapEntityLayer { });
    _mapIndex = 0;
    return true;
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
    _mapEntityLayers.assign(_maps.size(), vchar64::MapEntityLayer { });
    if (isBitmapMode()) {
        _screenColorMaps.assign(_maps.size(), ScreenColorMapBuffer(expected_cells, kDefaultScreenColor));
    } else {
        _screenColorMaps.clear();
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

    const bool bitmap_mode = isBitmapMode();
    if (bitmap_mode && screen_color_cells.empty()) {
        screen_color_cells.assign(expected_cells, kDefaultScreenColor);
    }

    // All validation passed; commit atomically without clearing entity layers.
    const size_t active = static_cast<size_t>(
        std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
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

    if (bitmap_mode) {
        if (_screenColorMaps.size() != _maps.size()) {
            const size_t old_size = _screenColorMaps.size();
            _screenColorMaps.resize(_maps.size());
            for (size_t i = old_size; i < _maps.size(); ++i) {
                const QSize existing_size = _mapSizes[i];
                const size_t cells = static_cast<size_t>(std::max(1, existing_size.width()))
                    * static_cast<size_t>(std::max(1, existing_size.height()));
                _screenColorMaps[i].assign(cells, kDefaultScreenColor);
            }
        }
        _screenColorMaps[active] = std::move(screen_color_cells);
    } else {
        _screenColorMaps.clear();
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

    std::vector<uint16_t> new_table = vchar64::materializeArbitraryTileTable(*this, properties);
    _tileProperties = properties;
    _tileTable = std::move(new_table);
    ++_tileTableRevision;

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
    _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
    static_cast<void>(ClampTerrainSetsToMaxTiles(_terrainSets, limit));
    static_cast<void>(ClampTileAnimations(_animationSet, limit));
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

    _tileProperties = properties;
    _tileTable = std::move(tile_table);
    ++_tileTableRevision;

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
    _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
    static_cast<void>(ClampTerrainSetsToMaxTiles(_terrainSets, limit));
    static_cast<void>(ClampTileAnimations(_animationSet, limit));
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
    _fontKerning.normalize(maxTiles(), _tileProperties.size.width() * 8);
}

void State::paste(int offset, const ClipboardPayload& payload, bool tile_refs_only)
{
    if (payload.count <= 0 || payload.blockSize <= 0) {
        return;
    }
    if (payload.type == CopyRange::TILES && payload.tileProperties.size != _tileProperties.size) {
        qWarning() << "Cannot paste tiles with mismatched dimensions:"
                   << payload.tileProperties.size << "vs" << _tileProperties.size;
        return;
    }
    if (payload.type == CopyRange::MAP && payload.mapCells.empty()) {
        return;
    }
    _undoStack->push(new PasteCommand(this, offset, payload, tile_refs_only));
}

void State::cut(const CopyRange& copy_range)
{
    if (copy_range.count <= 0 || copy_range.blockSize <= 0) {
        return;
    }
    _undoStack->push(new CutCommand(this, copy_range));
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

bool State::canRotateTile(int tile_index) const noexcept
{
    if (!isValidTileIndex(tile_index)) {
        return false;
    }
    // 90-degree in-place rotation requires an N x N character grid where every
    // sub-cell maps to a valid character; rotating partial Formulaic tiles would
    // drop valid glyphs into unmapped (-1) slots and overwrite live glyphs with 0.
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    if (tile_width != tile_height) {
        return false;
    }
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            if (getTileCharIndex(tile_index, sub_x, sub_y) < 0) {
                return false;
            }
        }
    }
    // VIC-II Multicolor glyphs are 4x8 double-wide pixels (2:1 aspect ratio);
    // rotating 4x8 into 8x4 cannot map losslessly back onto 2-bit pixel pairs.
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF
        && _characterMode == CHARACTER_MODE_MULTICOLOR) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char >= 0 && shouldBeDisplayedInMulticolorForChar(sub_char)) {
                    return false;
                }
            }
        }
    } else if (shouldBeDisplayedInMulticolor2(tile_index)) {
        return false;
    }
    // In ECM, tiles whose sub-characters alias the same physical glyph cannot
    // be rotated or undone losslessly in place.
    if (hasAliasedSubChars(tile_index)) {
        return false;
    }
    return true;
}

uint8_t State::reverseCharRowBits(uint8_t row_byte, bool is_multicolor_tile) noexcept
{
    if (is_multicolor_tile) {
        // Swap 2-bit pixel pairs [7:6]<->[1:0] and [5:4]<->[3:2] intact so
        // Multicolor pen codes 01 ($D022) and 10 ($D023) never transpose.
        return static_cast<uint8_t>(
            ((row_byte & 0x03U) << 6U)
            | ((row_byte & 0x0CU) << 2U)
            | ((row_byte & 0x30U) >> 2U)
            | ((row_byte & 0xC0U) >> 6U));
    }

    uint8_t reversed = 0U;
    for (unsigned int bit = 0U; bit < 8U; ++bit) {
        reversed = static_cast<uint8_t>(
            reversed | (((static_cast<unsigned int>(row_byte) >> bit) & 0x01U) << (7U - bit)));
    }
    return reversed;
}

void State::tilePaint(int tile_index, const QPoint& point, int pen, bool mergeable)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new PaintTileCommand(this, tile_index, point, pen, mergeable));
}

void State::tilePaintPixels(int tile_index, const QList<QPoint>& points, int pen, bool mergeable)
{
    if (!isValidTileIndex(tile_index) || points.isEmpty() || pen < 0 || pen >= PEN_MAX) {
        return;
    }
    _undoStack->push(new PaintTileCommand(this, tile_index, points, pen, mergeable));
}

void State::tileFloodFill(int tile_index, const QPoint& pixel_pos, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }
    const int max_px_x = _tileProperties.size.width() * 8;
    const int max_px_y = _tileProperties.size.height() * 8;
    if (pixel_pos.x() < 0 || pixel_pos.x() >= max_px_x
        || pixel_pos.y() < 0 || pixel_pos.y() >= max_px_y) {
        return;
    }
    const int start_char = getTileCharIndex(tile_index, pixel_pos.x() / 8, pixel_pos.y() / 8);
    if (start_char < 0 || start_char >= activeCharCount()) {
        return;
    }
    const bool is_start_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForChar(start_char)
        : shouldBeDisplayedInMulticolor2(tile_index);
    const int start_x = is_start_multicolor ? (pixel_pos.x() & ~1) : pixel_pos.x();
    const int target_value = tileGetPen(tile_index, QPoint(start_x, pixel_pos.y()));
    const int replacement_value = is_start_multicolor
        ? static_cast<int>(static_cast<unsigned int>(pen) & 0x03U)
        : (((pen == PEN_FOREGROUND) || (isBitmapHiResMode() && pen == PEN_MULTICOLOR1)) ? 1 : 0);
    if (target_value == replacement_value) {
        return;
    }
    _undoStack->push(new FloodFillTileCommand(this, tile_index, pixel_pos, pen));
}

void State::tileReflectHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ReflectTileHCommand(this, tile_index));
}

void State::tileReflectVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ReflectTileVCommand(this, tile_index));
}

void State::tileSwapPens(int tile_index, int pen_a, int pen_b)
{
    if (!isValidTileIndex(tile_index) || pen_a == pen_b
        || pen_a < 0 || pen_a >= PEN_MAX || pen_b < 0 || pen_b >= PEN_MAX) {
        return;
    }
    std::vector<int> chars;
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    chars.reserve(static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height));
    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index >= 0 && char_index < activeCharCount()) {
                chars.push_back(char_index);
            }
        }
    }
    if (chars.empty() || !WouldCharsSwapPensModify(*this, chars, pen_a, pen_b, tile_index)) {
        return;
    }
    _undoStack->push(new SwapPensCommand(
        this,
        std::move(chars),
        pen_a,
        pen_b,
        QObject::tr("Swap Pens in Tile #%1").arg(tile_index),
        nullptr,
        tile_index));
}

void State::charsSwapPens(const std::vector<int>& char_indices, int pen_a, int pen_b)
{
    if (!WouldCharsSwapPensModify(*this, char_indices, pen_a, pen_b, -1)) {
        return;
    }
    _undoStack->push(new SwapPensCommand(this, char_indices, pen_a, pen_b));
}

void State::swapChars(int char_a, int char_b)
{
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : activeCharCount();
    const int physical_char_a = effectiveCharIndex(char_a);
    const int physical_char_b = effectiveCharIndex(char_b);
    if (physical_char_a < 0 || physical_char_a >= limit
        || physical_char_b < 0 || physical_char_b >= limit
        || physical_char_a == physical_char_b) {
        return;
    }
    _undoStack->push(new SwapCharsCommand(this, physical_char_a, physical_char_b));
}

void State::swapTiles(int tile_a, int tile_b)
{
    if (!isValidTileIndex(tile_a) || !isValidTileIndex(tile_b) || tile_a == tile_b) {
        return;
    }
    if (!isArbitraryTileLayout() && isExtendedColorMode()
        && !BuildFormulaicEcmTileSwapPlan(*this, tile_a, tile_b, nullptr)) {
        return;
    }
    _undoStack->push(new SwapTilesCommand(this, tile_a, tile_b));
}

void State::charInsertAt(int char_index)
{
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : activeCharCount();
    const int physical_char_index = effectiveCharIndex(char_index);
    if (physical_char_index < 0 || physical_char_index >= limit) {
        return;
    }
    _undoStack->push(new ModifyCharSlotCommand(this, physical_char_index, /*isInsert=*/true));
}

void State::charDeleteAt(int char_index)
{
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : activeCharCount();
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
    if (isBitmapMode() || !IsValidTileProperties(new_tile_properties, _characterMode)) {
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

    // Clamp any existing map cells whose tile index exceeds the new tileset bound.
    for (MapBuffer& map_buffer : after.maps) {
        for (uint16_t& cell : map_buffer) {
            if (static_cast<int>(cell) >= new_max_tiles) {
                cell = 0U;
            }
        }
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
    if (after.fontKerning.enabled) {
        after.fontKerning.normalize(new_max_tiles, after.tileProperties.size.width() * 8);
    }
    for (vchar64::TerrainSet& terrain_set : after.terrainSets) {
        terrain_set.clampTileIndices(new_max_tiles);
    }
    static_cast<void>(ClampTileAnimations(after.animationSet, new_max_tiles));
    after.tileIndex = std::clamp(after.tileIndex, 0, std::max(0, new_max_tiles - 1));

    const TilesetSnapshot before = _captureTilesetSnapshot();
    if (before.tileProperties == after.tileProperties
        && before.tileTable == after.tileTable
        && before.tileColors == after.tileColors
        && before.charColors == after.charColors
        && before.foregroundColorMode == after.foregroundColorMode
        && before.maps == after.maps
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

void State::tileInvert(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new InvertTileCommand(this, tile_index));
}

void State::tileClear(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new ClearTileCommand(this, tile_index));
}

void State::tileFlipHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new FlipTileHCommand(this, tile_index));
}

void State::tileFlipVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new FlipTileVCommand(this, tile_index));
}

void State::tileRotate(int tile_index)
{
    if (!canRotateTile(tile_index)) {
        return;
    }
    _undoStack->push(new RotateTileCommand(this, tile_index));
}

void State::tileShiftLeft(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftLeftTileCommand(this, tile_index));
}

void State::tileShiftRight(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftRightTileCommand(this, tile_index));
}

void State::tileShiftUp(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftUpTileCommand(this, tile_index));
}

void State::tileShiftDown(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftDownTileCommand(this, tile_index));
}

int State::tileGetPen(int tile_index, const QPoint& position) const
{
    if (!isValidTileIndex(tile_index)) {
        return 0;
    }

    const int px_x = position.x();
    const int px_y = position.y();
    const int max_px_x = _tileProperties.size.width() * 8;
    const int max_px_y = _tileProperties.size.height() * 8;
    if (px_x < 0 || px_x >= max_px_x || px_y < 0 || px_y >= max_px_y) {
        return 0;
    }

    const int bit_index = (px_x % 8) + (px_y % 8) * 8;
    const int char_index = getTileCharIndex(tile_index, px_x / 8, px_y / 8);
    if (char_index < 0 || char_index >= activeCharCount()) {
        return 0;
    }

    const int effective_char = effectiveCharIndex(char_index);
    const uint8_t row_byte = _charset[static_cast<size_t>(effective_char) * 8U
        + static_cast<size_t>(bit_index / 8)];
    const unsigned int bit_in_row = static_cast<unsigned int>(bit_index % 8);

    const bool is_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForChar(char_index)
        : shouldBeDisplayedInMulticolor2(tile_index);
    if (!is_multicolor) {
        const unsigned int shift = 7U - bit_in_row;
        return static_cast<int>((row_byte >> shift) & 0x01U);
    }

    const unsigned int shift = (7U - bit_in_row) & 0xFEU;
    return static_cast<int>((row_byte & kMulticolorMasks[bit_in_row]) >> shift);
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
    ScreenColorMapBuffer* const active_screen_map = (!_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;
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
    ScreenColorMapBuffer* const active_screen_map = (restore_screen_colors && !_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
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
    if (static_cast<size_t>(_mapIndex) < _mapSizes.size() && _mapSizes[static_cast<size_t>(_mapIndex)].isValid()) {
        _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];
    }

    emit mapIndexUpdated(_mapIndex);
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
    if (map_index < static_cast<int>(_mapEntityLayers.size())) {
        _mapEntityLayers.erase(_mapEntityLayers.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    const int new_count = getMapCount();
    const int target_index = (next_map_index >= 0) ? next_map_index : map_index;
    _mapIndex = std::clamp(target_index, 0, new_count - 1);
    if (static_cast<size_t>(_mapIndex) < _mapSizes.size() && _mapSizes[static_cast<size_t>(_mapIndex)].isValid()) {
        _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];
    }

    emit mapIndexUpdated(_mapIndex);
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
    if (!_screenColorMaps.empty()) {
        MoveVectorElement(_screenColorMaps, from_index, to_index);
    }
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
    const vchar64::MapEntityLayer* entity_layer)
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
    if (_mapEntityLayers.size() != static_cast<size_t>(count)) {
        _mapEntityLayers.resize(static_cast<size_t>(count));
    }
    _mapEntityLayers.insert(
        _mapEntityLayers.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        std::move(clamped_entities));
    if (!_screenColorMaps.empty()) {
        ScreenColorMapBuffer inserted_screen_colors = screen_color_cells.empty()
            ? ScreenColorMapBuffer(expected_cells, kDefaultScreenColor)
            : screen_color_cells;
        const int clamped_screen_index = std::clamp(clamped_index, 0, static_cast<int>(_screenColorMaps.size()));
        _screenColorMaps.insert(
            _screenColorMaps.begin() + static_cast<std::ptrdiff_t>(clamped_screen_index),
            std::move(inserted_screen_colors));
    }
    _mapIndex = clamped_index;
    _mapSize = effective_size;

    emit mapIndexUpdated(_mapIndex);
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

void State::_pasteCharsPayload(int dst_char_start, const ClipboardPayload& payload)
{
    const int src_char_count = static_cast<int>(payload.charset.size() / 8U);
    const int dst_char_count = activeCharCount();
    if (payload.type != CopyRange::CHARS
        || src_char_count <= 0
        || dst_char_start < 0 || dst_char_start >= dst_char_count
        || payload.offset < 0 || payload.offset >= src_char_count
        || payload.blockSize <= 0 || payload.count <= 0) {
        return;
    }

    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);
    const int stride = payload.blockSize + std::max(0, payload.skip);

    int dst_char = dst_char_start;
    int src_char = payload.offset;
    int remaining = payload.count;

    bool any_char_color_updated = false;
    bool any_char_material_updated = false;

    while (remaining > 0 && dst_char < dst_char_count && src_char < src_char_count) {
        const int chars_to_copy = std::min({ payload.blockSize,
            dst_char_count - dst_char,
            src_char_count - src_char });
        if (chars_to_copy <= 0) {
            break;
        }
        if (isExtendedColorMode()) {
            for (int col = 0; col < chars_to_copy; ++col) {
                const int effective_dst = effectiveCharIndex(dst_char + col);
                const size_t src_char_index = static_cast<size_t>(src_char + col);
                const size_t dst_char_index = static_cast<size_t>(dst_char + col);
                std::memcpy(
                    _charset.data() + static_cast<size_t>(effective_dst) * 8U,
                    payload.charset.data() + src_char_index * 8U,
                    8U);
                if (src_char_index < payload.tileColors.size() && dst_char_index < _tileColors.size()) {
                    _tileColors[dst_char_index] = static_cast<uint8_t>(payload.tileColors[src_char_index] & 0x0FU);
                }
                if (src_char_index < payload.charColors.size() && dst_char_index < _charColors.size()) {
                    _charColors[dst_char_index] = static_cast<uint8_t>(payload.charColors[src_char_index] & 0x0FU);
                    any_char_color_updated = true;
                }
                if (src_char_index < payload.charMaterials.size()) {
                    setCharMaterialDirect(dst_char + col, payload.charMaterials[src_char_index]);
                    any_char_material_updated = true;
                }
                emit bytesUpdated(effective_dst * 8, 8);
            }
        } else {
            const int bytes_to_copy = chars_to_copy * 8;
            std::memcpy(
                _charset.data() + static_cast<size_t>(dst_char) * 8U,
                payload.charset.data() + static_cast<size_t>(src_char) * 8U,
                static_cast<size_t>(bytes_to_copy));

            for (int col = 0; col < chars_to_copy; ++col) {
                const size_t src_char_index = static_cast<size_t>(src_char + col);
                const size_t dst_char_index = static_cast<size_t>(dst_char + col);
                if (src_char_index < payload.tileColors.size() && dst_char_index < _tileColors.size()) {
                    _tileColors[dst_char_index] = static_cast<uint8_t>(payload.tileColors[src_char_index] & 0x0FU);
                }
                if (src_char_index < payload.tileScreenColors.size() && dst_char_index < _tileScreenColors.size()) {
                    _tileScreenColors[dst_char_index] = payload.tileScreenColors[src_char_index];
                }
                if (src_char_index < payload.charColors.size() && dst_char_index < _charColors.size()) {
                    _charColors[dst_char_index] = static_cast<uint8_t>(payload.charColors[src_char_index] & 0x0FU);
                    any_char_color_updated = true;
                }
                if (src_char_index < payload.charScreenColors.size()) {
                    setCharScreenColorDirect(dst_char + col, payload.charScreenColors[src_char_index]);
                    any_char_color_updated = true;
                }
                if (src_char_index < payload.charMaterials.size()) {
                    setCharMaterialDirect(dst_char + col, payload.charMaterials[src_char_index]);
                    any_char_material_updated = true;
                }
            }

            emit bytesUpdated(dst_char * 8, bytes_to_copy);
        }

        dst_char += stride;
        src_char += stride;
        --remaining;
    }

    emit charsetUpdated();
    if (any_char_color_updated) {
        emit charColorUpdated(-1);
    }
    if (any_char_material_updated) {
        emit charMaterialUpdated(-1);
    }
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    emit contentsChanged();
}

void State::_pasteTilesPayload(int dst_tile_start, const ClipboardPayload& payload, bool tile_refs_only)
{
    if (payload.type != CopyRange::TILES
        || dst_tile_start < 0 || dst_tile_start >= maxTiles()
        || payload.offset < 0 || payload.blockSize <= 0 || payload.count <= 0) {
        return;
    }

    if (payload.tileProperties.size != _tileProperties.size) {
        qWarning() << "Tile paste skipped due to size mismatch:"
                   << payload.tileProperties.size << "vs" << _tileProperties.size;
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int tile_area = tile_width * tile_height;
    if (tile_area <= 0 || tile_area > kMaxTileArea) {
        return;
    }

    const int src_char_count = static_cast<int>(payload.charset.size() / 8U);
    if (!tile_refs_only && src_char_count <= 0) {
        return;
    }
    const int dst_char_count = activeCharCount();
    const int src_max_tiles = (payload.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY)
        ? std::clamp(payload.tileProperties.tileCount, 1, kMaxBitmapTiles)
        : formulaMaxTiles(payload.tileProperties, src_char_count);
    const bool src_is_arbitrary = (payload.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY);
    const bool dst_is_arbitrary = isArbitraryTileLayout();
    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);

    std::bitset<kMaxBitmapChars> copied_effective_chars;
    int src_skip = 0;
    int dst_skip = 0;
    int remaining = payload.count;
    bool any_table_updated = false;

    while (remaining > 0) {
        for (int i = 0; i < payload.blockSize; ++i) {
            const int src_tile = payload.offset + i + src_skip;
            const int dst_tile = dst_tile_start + i + dst_skip;
            if (src_tile < 0 || src_tile >= src_max_tiles || dst_tile < 0 || dst_tile >= maxTiles()) {
                break;
            }

            if (static_cast<size_t>(src_tile) < payload.tileColors.size()
                && static_cast<size_t>(dst_tile) < _tileColors.size()) {
                _tileColors[static_cast<size_t>(dst_tile)] = static_cast<uint8_t>(
                    payload.tileColors[static_cast<size_t>(src_tile)] & 0x0FU);
            }
            if (static_cast<size_t>(src_tile) < payload.tileScreenColors.size()
                && static_cast<size_t>(dst_tile) < _tileScreenColors.size()) {
                _tileScreenColors[static_cast<size_t>(dst_tile)] = payload.tileScreenColors[static_cast<size_t>(src_tile)];
            }

            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    int src_char_index = -1;
                    if (src_is_arbitrary) {
                        const size_t src_offset = TileTableOffset(src_tile, sub_x, sub_y, tile_width, tile_height);
                        if (src_offset < payload.tileTable.size()) {
                            src_char_index = static_cast<int>(payload.tileTable[src_offset]);
                        }
                    } else {
                        src_char_index = formulaTileCharIndex(
                            payload.tileProperties,
                            src_tile,
                            sub_x,
                            sub_y,
                            src_char_count);
                    }

                    if (dst_is_arbitrary) {
                        const uint16_t resolved_char = (src_char_index >= 0 && src_char_index < dst_char_count)
                            ? static_cast<uint16_t>(src_char_index)
                            : uint16_t { 0U };
                        const size_t dst_offset = TileTableOffset(dst_tile, sub_x, sub_y, tile_width, tile_height);
                        if (dst_offset < _tileTable.size()) {
                            _tileTable[dst_offset] = resolved_char;
                            any_table_updated = true;
                        }
                        if (!tile_refs_only
                            && src_char_index >= 0 && src_char_index < src_char_count && src_char_index < dst_char_count
                            && static_cast<size_t>(src_char_index) * 8U + 8U <= payload.charset.size()) {
                            const int effective_char_index = effectiveCharIndex(src_char_index);
                            if (!copied_effective_chars.test(static_cast<size_t>(effective_char_index))) {
                                copied_effective_chars.set(static_cast<size_t>(effective_char_index));
                                std::copy_n(
                                    payload.charset.data() + static_cast<size_t>(src_char_index) * 8U,
                                    8U,
                                    _charset.data() + static_cast<size_t>(effective_char_index) * 8U);
                                emit bytesUpdated(effective_char_index * 8, 8);
                            }
                        }
                    } else {
                        const int dst_char_index = getTileCharIndex(dst_tile, sub_x, sub_y);
                        if (src_char_index >= 0 && src_char_index < src_char_count
                            && static_cast<size_t>(src_char_index) * 8U + 8U <= payload.charset.size()
                            && dst_char_index >= 0 && dst_char_index < dst_char_count) {
                            const int effective_dst_char = effectiveCharIndex(dst_char_index);
                            std::copy_n(
                                payload.charset.data() + static_cast<size_t>(src_char_index) * 8U,
                                8U,
                                _charset.data() + static_cast<size_t>(effective_dst_char) * 8U);
                            emit bytesUpdated(effective_dst_char * 8, 8);
                        }
                    }
                }
            }
        }
        src_skip += std::max(0, payload.skip) + payload.blockSize;
        dst_skip += std::max(0, payload.skip) + payload.blockSize;
        --remaining;
    }

    if (any_table_updated) {
        ++_tileTableRevision;
        emit tileCompositionUpdated(-1);
    }
    emit charsetUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    emit contentsChanged();
}

void State::_pasteMap(
    int dst_offset,
    const CopyRange& copy_range,
    const uint16_t* orig_buffer,
    const uint8_t* color_buffer,
    const uint8_t* screen_color_buffer)
{
    const int dst_width = _mapSize.width();
    const int dst_height = _mapSize.height();
    if (orig_buffer == nullptr || dst_width <= 0 || dst_height <= 0
        || dst_offset < 0 || copy_range.offset < 0
        || copy_range.blockSize <= 0 || copy_range.count <= 0) {
        return;
    }

    const uint64_t dst_total = static_cast<uint64_t>(dst_width) * static_cast<uint64_t>(dst_height);
    if (static_cast<uint64_t>(dst_offset) >= dst_total) {
        return;
    }

    const int dst_x = dst_offset % dst_width;
    const int dst_y = dst_offset / dst_width;
    const int cols_to_copy = std::clamp(copy_range.blockSize, 0, dst_width - dst_x);
    const int rows_to_copy = std::clamp(copy_range.count, 0, dst_height - dst_y);
    if (cols_to_copy <= 0 || rows_to_copy <= 0) {
        return;
    }

    const uint64_t tight_cells = static_cast<uint64_t>(copy_range.blockSize)
        * static_cast<uint64_t>(copy_range.count);
    const uint64_t row_width_cells = (copy_range.sourceRowWidth >= copy_range.blockSize)
        ? (static_cast<uint64_t>(copy_range.sourceRowWidth) * static_cast<uint64_t>(copy_range.count))
        : 0ULL;
    const bool has_explicit_row_width = (copy_range.offset == 0 && copy_range.skip <= 0)
        && (row_width_cells > 0ULL)
        && (copy_range.bufferSize > 0 && static_cast<uint64_t>(copy_range.bufferSize) == row_width_cells);
    const bool is_tight_buffer = (copy_range.offset == 0)
        && ((copy_range.bufferSize > 0 && static_cast<uint64_t>(copy_range.bufferSize) == tight_cells)
            || (copy_range.bufferSize <= 0 && copy_range.skip <= 0));
    const int src_stride = has_explicit_row_width
        ? copy_range.sourceRowWidth
        : (is_tight_buffer
                  ? copy_range.blockSize
                  : (copy_range.blockSize + std::max(0, copy_range.skip)));

    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = (!_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;
    for (int row = 0; row < rows_to_copy; ++row) {
        const uint64_t src_row_offset = static_cast<uint64_t>(copy_range.offset)
            + static_cast<uint64_t>(row) * static_cast<uint64_t>(src_stride);
        int valid_cols = cols_to_copy;
        if (copy_range.bufferSize > 0) {
            if (src_row_offset >= static_cast<uint64_t>(copy_range.bufferSize)) {
                break;
            }
            const uint64_t available = static_cast<uint64_t>(copy_range.bufferSize) - src_row_offset;
            valid_cols = static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(cols_to_copy), available));
        }
        if (valid_cols <= 0) {
            break;
        }

        const size_t dst_row_offset = MapLinearIndex(dst_x, dst_y + row, dst_width);
        const uint16_t max_valid_tile = static_cast<uint16_t>(std::max(1, maxTiles()) - 1);
        for (int col = 0; col < valid_cols; ++col) {
            const uint16_t pasted_tile = orig_buffer[static_cast<size_t>(src_row_offset) + static_cast<size_t>(col)];
            active_map[dst_row_offset + static_cast<size_t>(col)] = std::min(pasted_tile, max_valid_tile);
        }
        if (color_buffer != nullptr) {
            for (int col = 0; col < valid_cols; ++col) {
                active_color_map[dst_row_offset + static_cast<size_t>(col)] = static_cast<uint8_t>(
                    color_buffer[static_cast<size_t>(src_row_offset) + static_cast<size_t>(col)] & 0x0FU);
            }
        }
        if (active_screen_map != nullptr && screen_color_buffer != nullptr) {
            std::copy_n(
                screen_color_buffer + static_cast<size_t>(src_row_offset),
                static_cast<size_t>(valid_cols),
                active_screen_map->data() + dst_row_offset);
        }
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_cutChars(const CopyRange& copy_range)
{
    const int char_limit = activeCharCount();
    if (copy_range.type != CopyRange::CHARS
        || copy_range.offset < 0
        || copy_range.offset >= char_limit
        || copy_range.blockSize <= 0
        || copy_range.count <= 0) {
        return;
    }

    const int stride = copy_range.blockSize + std::max(0, copy_range.skip);
    int dst_char = copy_range.offset;
    int remaining = copy_range.count;

    while (remaining > 0 && dst_char < char_limit) {
        const int chars_to_clear = std::min(copy_range.blockSize, char_limit - dst_char);
        if (chars_to_clear <= 0) {
            break;
        }
        if (isExtendedColorMode()) {
            for (int col = 0; col < chars_to_clear; ++col) {
                const int effective_dst = effectiveCharIndex(dst_char + col);
                std::fill_n(_charset.data() + static_cast<size_t>(effective_dst) * 8U, 8U, uint8_t { 0U });
                emit bytesUpdated(effective_dst * 8, 8);
            }
        } else {
            const int bytes_to_clear = chars_to_clear * 8;
            std::fill_n(
                _charset.data() + static_cast<size_t>(dst_char) * 8U,
                static_cast<size_t>(bytes_to_clear),
                uint8_t { 0U });
            emit bytesUpdated(dst_char * 8, bytes_to_clear);
        }
        dst_char += stride;
        --remaining;
    }

    emit charsetUpdated();
    emit contentsChanged();
}

void State::_cutTiles(const CopyRange& copy_range)
{
    if (copy_range.type != CopyRange::TILES
        || copy_range.offset < 0
        || copy_range.blockSize <= 0
        || copy_range.count <= 0) {
        return;
    }

    const int row_stride = copy_range.blockSize + std::max(0, copy_range.skip);
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int total_tiles = maxTiles();
    const bool is_arbitrary = isArbitraryTileLayout();

    for (int row = 0; row < copy_range.count; ++row) {
        for (int col = 0; col < copy_range.blockSize; ++col) {
            const int tile_index = copy_range.offset + row * row_stride + col;
            if (tile_index < 0 || tile_index >= total_tiles) {
                break;
            }
            if (is_arbitrary) {
                const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
                const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
                if (row_offset + tile_area <= _tileTable.size()) {
                    std::fill_n(_tileTable.data() + row_offset, tile_area, uint16_t { 0U });
                }
            } else {
                const int char_limit = activeCharCount();
                for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        const int char_index = getTileCharIndex(tile_index, sub_x, sub_y);
                        if (char_index >= 0 && char_index < char_limit) {
                            const int effective_char_index = effectiveCharIndex(char_index);
                            std::fill_n(
                                _charset.data() + static_cast<size_t>(effective_char_index) * 8U,
                                8U,
                                uint8_t { 0U });
                            emit bytesUpdated(effective_char_index * 8, 8);
                        }
                    }
                }
            }
        }
    }

    if (is_arbitrary) {
        ++_tileTableRevision;
        emit tileCompositionUpdated(-1);
    } else {
        emit charsetUpdated();
    }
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
        for (MapBuffer& map_buffer : _maps) {
            for (uint16_t& cell : map_buffer) {
                if (cell >= static_cast<uint16_t>(clamped_insert)
                    && cell < static_cast<uint16_t>(max_allowed - 1)) {
                    ++cell;
                }
            }
        }
    }

    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(maxTiles(), tile_width * 8);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::GlyphSpacingMetric metric = (inserted_metric != nullptr)
            ? *inserted_metric
            : vchar64::GlyphSpacingMetric { 0, static_cast<uint16_t>(tile_width * 8), 0U };
        _fontKerning.onTileInserted(clamped_insert, metric, maxTiles());
        kerning_changed = true;
    }

    bool terrain_sets_changed = false;
    if (restore_terrain_sets != nullptr) {
        std::vector<vchar64::TerrainSet> restored = *restore_terrain_sets;
        const int current_max = maxTiles();
        for (vchar64::TerrainSet& terrain_set : restored) {
            terrain_set.clampTileIndices(current_max);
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
            terrain_set.remapTileIndices(old_to_new);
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
        for (MapBuffer& map_buffer : _maps) {
            for (uint16_t& cell : map_buffer) {
                if (cell == deleted_cell) {
                    cell = 0U;
                } else if (cell > deleted_cell) {
                    --cell;
                }
            }
        }
    } else if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
        _maps = *restore_maps;
    }

    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(maxTiles(), tile_width * 8);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        _fontKerning.onTileRemoved(remove_index, maxTiles());
        kerning_changed = true;
    }

    bool terrain_sets_changed = false;
    if (restore_terrain_sets != nullptr) {
        std::vector<vchar64::TerrainSet> restored = *restore_terrain_sets;
        const int current_max = maxTiles();
        for (vchar64::TerrainSet& terrain_set : restored) {
            terrain_set.clampTileIndices(current_max);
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
            terrain_set.remapTileIndices(old_to_new);
        }
        terrain_sets_changed = (_terrainSets != before_terrain_sets);
    } else if (!_terrainSets.empty()) {
        const std::vector<vchar64::TerrainSet> before_terrain_sets = _terrainSets;
        const int current_max = maxTiles();
        for (vchar64::TerrainSet& terrain_set : _terrainSets) {
            terrain_set.clampTileIndices(current_max);
        }
        terrain_sets_changed = (_terrainSets != before_terrain_sets);
    }

    bool animations_changed = false;
    if (restore_animation_set != nullptr) {
        if (_animationSet != *restore_animation_set) {
            _animationSet = *restore_animation_set;
            animations_changed = true;
        }
    } else if (remap_maps && !_animationSet.tileAnimations.empty()) {
        animations_changed = RemapTileAnimationsOnRemove(_animationSet, remove_index);
    } else if (!_animationSet.tileAnimations.empty()) {
        animations_changed = ClampTileAnimations(_animationSet, maxTiles());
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
    const vchar64::AnimationSet* restore_animation_set)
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

    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(limit, _tileProperties.size.width() * 8);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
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
    if (map_changed) {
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
    const vchar64::AnimationSet* animation_set)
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
    _screenColorMaps = screen_color_maps;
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
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(limit, _tileProperties.size.width() * 8);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
        kerning_changed = (_fontKerning != before_kerning);
    }

    _tileIndex = std::clamp(tile_index, 0, limit - 1);
    _charIndex = std::clamp(char_index, 0, activeCharCount() - 1);

    emit characterModeChanged(mode);
    const bool is_multicolor = isAnyMulticolorMode();
    if (was_multicolor != is_multicolor) {
        emit multicolorModeToggled(is_multicolor);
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
    if (!IsValidTileProperties(snapshot.tileProperties, _characterMode)) {
        return;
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

    // Materialize `next_tile_table` before overwriting `_tileProperties` so any
    // fallback call reads the prior layout dimensions rather than the new properties.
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
        for (size_t i = 0U; i < _maps.size(); ++i) {
            if (_maps[i].size() == snapshot.maps[i].size()) {
                _maps[i] = snapshot.maps[i];
            }
        }
    }

    vchar64::FontKerningTable next_kerning = snapshot.fontKerning;
    next_kerning.normalize(maxTiles(), _tileProperties.size.width() * 8);
    const bool kerning_changed = (_fontKerning != next_kerning);
    _fontKerning = std::move(next_kerning);

    const int current_max_tiles = maxTiles();
    std::vector<vchar64::TerrainSet> next_terrain_sets = snapshot.terrainSets;
    for (vchar64::TerrainSet& terrain_set : next_terrain_sets) {
        terrain_set.clampTileIndices(current_max_tiles);
    }
    const bool terrain_sets_changed = (_terrainSets != next_terrain_sets);
    _terrainSets = std::move(next_terrain_sets);

    const bool animations_changed = (_animationSet != snapshot.animationSet);
    _animationSet = snapshot.animationSet;

    // Clamp cursors before emitting tilePropertiesUpdated() so BigCharWidget
    // and TilesetWidget never observe an out-of-range _tileIndex.
    _tileIndex = std::clamp(snapshot.tileIndex, 0, maxTiles() - 1);
    _charIndex = std::clamp(snapshot.charIndex, 0, activeCharCount() - 1);

    // Emit tileIndexUpdated, charIndexUpdated, and multicolorModeToggled unconditionally
    // because tile composition or color attributes at an unchanged numeric index may differ.
    emit tilePropertiesUpdated();
    emit tileIndexUpdated(_tileIndex);
    emit charIndexUpdated(_charIndex);
    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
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

void State::_tileInvert(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    std::bitset<kMaxBitmapChars> inverted_chars;

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const int effective_char = effectiveCharIndex(char_index);
            // Deduplicate physical glyphs so self-aliased tiles invert each glyph once and undo stays self-inverse.
            const size_t bit_pos = static_cast<size_t>(effective_char);
            if (inverted_chars.test(bit_pos)) {
                continue;
            }
            inverted_chars.set(bit_pos);
            const size_t char_base = static_cast<size_t>(effective_char) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[char_base + row] = static_cast<uint8_t>(~_charset[char_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileClear(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    if (isArbitraryTileLayout()) {
        // Clear only this tile's _tileTable row so sibling tiles sharing the same glyphs stay intact.
        const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
        const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
        if (row_offset + tile_area <= _tileTable.size()) {
            std::fill_n(_tileTable.data() + row_offset, tile_area, uint16_t { 0U });
        }
        ++_tileTableRevision;
        emit tileCompositionUpdated(tile_index);
        emit contentsChanged();
        return;
    }

    const int char_limit = activeCharCount();
    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            std::fill_n(_charset.data() + char_base, 8U, uint8_t { 0U });
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileFlipHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const bool is_multicolor_char = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
                ? shouldBeDisplayedInMulticolorForChar(char_index)
                : shouldBeDisplayedInMulticolor2(tile_index);
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[char_base + row] = reverseCharRowBits(
                    _charset[char_base + row],
                    is_multicolor_char);
            }
        }
    }

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width / 2; ++x) {
            const int left_char = getTileCharIndex(tile_index, x, y);
            const int right_char = getTileCharIndex(tile_index, tile_width - 1 - x, y);
            if (left_char < 0 || left_char >= char_limit || right_char < 0 || right_char >= char_limit) {
                continue;
            }
            const size_t left_base = static_cast<size_t>(effectiveCharIndex(left_char)) * 8U;
            const size_t right_base = static_cast<size_t>(effectiveCharIndex(right_char)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                std::swap(_charset[left_base + row], _charset[right_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileFlipVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            for (size_t row = 0U; row < 4U; ++row) {
                std::swap(_charset[char_base + row], _charset[char_base + (7U - row)]);
            }
        }
    }

    for (int y = 0; y < tile_height / 2; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int top_char = getTileCharIndex(tile_index, x, y);
            const int bottom_char = getTileCharIndex(tile_index, x, tile_height - 1 - y);
            if (top_char < 0 || top_char >= char_limit || bottom_char < 0 || bottom_char >= char_limit) {
                continue;
            }
            const size_t top_base = static_cast<size_t>(effectiveCharIndex(top_char)) * 8U;
            const size_t bottom_base = static_cast<size_t>(effectiveCharIndex(bottom_char)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                std::swap(_charset[top_base + row], _charset[bottom_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileReflectHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int pixel_width = _tileProperties.size.width() * 8;
    const int pixel_height = _tileProperties.size.height() * 8;
    const int half_width = pixel_width / 2;
    const bool is_extended_color_mode = isExtendedColorMode();
    bool any_changed = false;

    for (int y = 0; y < pixel_height; ++y) {
        for (int x = 0; x < half_width; ++x) {
            const int src_char = getTileCharIndex(tile_index, x / 8, y / 8);
            if (src_char < 0 || src_char >= activeCharCount()) {
                continue;
            }
            const bool is_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
                ? shouldBeDisplayedInMulticolorForChar(src_char)
                : shouldBeDisplayedInMulticolor2(tile_index);
            const int raw_pen = tileGetPen(tile_index, QPoint(x, y));
            int pen = State::PEN_BACKGROUND;
            if (is_multicolor) {
                pen = raw_pen;
            } else if (raw_pen != 0) {
                pen = isBitmapHiResMode() ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND;
            }
            const int mirror_x = pixel_width - 1 - x;
            if (WriteTilePixelPen(*this, _charset, tile_index, QPoint(mirror_x, y), pen, is_extended_color_mode)) {
                any_changed = true;
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_tileReflectVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int pixel_height = tile_height * 8;
    const int half_height = pixel_height / 2;
    const int char_limit = activeCharCount();
    bool any_changed = false;

    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
        for (int y = 0; y < half_height; ++y) {
            const int mirror_y = pixel_height - 1 - y;
            const int src_char = getTileCharIndex(tile_index, sub_x, y / 8);
            const int dst_char = getTileCharIndex(tile_index, sub_x, mirror_y / 8);
            if (src_char < 0 || src_char >= char_limit || dst_char < 0 || dst_char >= char_limit) {
                continue;
            }
            const size_t src_offset = static_cast<size_t>(effectiveCharIndex(src_char)) * 8U
                + static_cast<size_t>(y % 8);
            const size_t dst_offset = static_cast<size_t>(effectiveCharIndex(dst_char)) * 8U
                + static_cast<size_t>(mirror_y % 8);
            if (_charset[dst_offset] != _charset[src_offset]) {
                _charset[dst_offset] = _charset[src_offset];
                any_changed = true;
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_tileFloodFill(int tile_index, const QPoint& pixel_pos, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }

    const int pixel_width = _tileProperties.size.width() * 8;
    const int pixel_height = _tileProperties.size.height() * 8;
    if (pixel_pos.x() < 0 || pixel_pos.x() >= pixel_width
        || pixel_pos.y() < 0 || pixel_pos.y() >= pixel_height) {
        return;
    }

    const int start_char = getTileCharIndex(tile_index, pixel_pos.x() / 8, pixel_pos.y() / 8);
    if (start_char < 0 || start_char >= activeCharCount()) {
        return;
    }
    const bool is_start_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForChar(start_char)
        : shouldBeDisplayedInMulticolor2(tile_index);
    const int start_x = is_start_multicolor ? (pixel_pos.x() & ~1) : pixel_pos.x();
    const int target_value = tileGetPen(tile_index, QPoint(start_x, pixel_pos.y()));

    const int replacement_value = is_start_multicolor
        ? static_cast<int>(static_cast<unsigned int>(pen) & 0x03U)
        : (((pen == PEN_FOREGROUND) || (isBitmapHiResMode() && pen == PEN_MULTICOLOR1)) ? 1 : 0);
    if (target_value == replacement_value) {
        return;
    }

    const bool is_extended_color_mode = isExtendedColorMode();
    std::vector<uint8_t> visited(static_cast<size_t>(pixel_width) * static_cast<size_t>(pixel_height), 0U);
    std::vector<QPoint> queue;
    queue.reserve(static_cast<size_t>(pixel_width) * static_cast<size_t>(pixel_height));
    queue.emplace_back(start_x, pixel_pos.y());
    visited[static_cast<size_t>(pixel_pos.y()) * static_cast<size_t>(pixel_width) + static_cast<size_t>(start_x)] = 1U;

    bool any_changed = false;
    for (size_t head = 0U; head < queue.size(); ++head) {
        const QPoint current_pos = queue[head];
        const int current_char_index = getTileCharIndex(tile_index, current_pos.x() / 8, current_pos.y() / 8);
        if (current_char_index < 0 || current_char_index >= activeCharCount()) {
            continue;
        }
        const bool is_current_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
            ? shouldBeDisplayedInMulticolorForChar(current_char_index)
            : shouldBeDisplayedInMulticolor2(tile_index);
        if (is_current_multicolor != is_start_multicolor) {
            continue;
        }
        if (tileGetPen(tile_index, current_pos) != target_value) {
            continue;
        }
        if (WriteTilePixelPen(*this, _charset, tile_index, current_pos, pen, is_extended_color_mode)) {
            any_changed = true;
        }

        const int step_x = is_current_multicolor ? 2 : 1;
        const std::array<QPoint, 4> neighbors { {
            QPoint(current_pos.x() - step_x, current_pos.y()),
            QPoint(current_pos.x() + step_x, current_pos.y()),
            QPoint(current_pos.x(), current_pos.y() - 1),
            QPoint(current_pos.x(), current_pos.y() + 1),
        } };
        for (const QPoint& next : neighbors) {
            if (next.x() < 0 || next.x() >= pixel_width || next.y() < 0 || next.y() >= pixel_height) {
                continue;
            }
            const int neighbor_x = is_current_multicolor ? (next.x() & ~1) : next.x();
            const size_t visited_index = static_cast<size_t>(next.y()) * static_cast<size_t>(pixel_width)
                + static_cast<size_t>(neighbor_x);
            if (visited[visited_index] == 0U) {
                visited[visited_index] = 1U;
                queue.emplace_back(neighbor_x, next.y());
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_charsSwapPens(
    const std::vector<int>& char_indices,
    int pen_a,
    int pen_b,
    int source_tile_index)
{
    if (char_indices.empty() || pen_a == pen_b
        || pen_a < 0 || pen_a >= PEN_MAX || pen_b < 0 || pen_b >= PEN_MAX) {
        return;
    }

    const int char_limit = activeCharCount();
    std::vector<uint8_t> seen(static_cast<size_t>(char_limit), 0U);
    bool any_changed = false;

    const unsigned int multicolor_a = static_cast<unsigned int>(pen_a) & 0x03U;
    const unsigned int multicolor_b = static_cast<unsigned int>(pen_b) & 0x03U;
    const bool a_is_fg1 = (pen_a == PEN_FOREGROUND) || (isBitmapHiResMode() && pen_a == PEN_MULTICOLOR1);
    const bool b_is_fg1 = (pen_b == PEN_FOREGROUND) || (isBitmapHiResMode() && pen_b == PEN_MULTICOLOR1);

    for (const int raw_char : char_indices) {
        if (raw_char < 0 || raw_char >= char_limit) {
            continue;
        }
        const int physical_char_index = effectiveCharIndex(raw_char);
        if (physical_char_index < 0 || physical_char_index >= char_limit
            || seen[static_cast<size_t>(physical_char_index)] != 0U) {
            continue;
        }
        seen[static_cast<size_t>(physical_char_index)] = 1U;

        const bool is_multicolor = (source_tile_index >= 0
                                       && _foregroundColorMode != FOREGROUND_COLOR_PER_CHAR_DEF)
            ? shouldBeDisplayedInMulticolor2(source_tile_index)
            : shouldBeDisplayedInMulticolorForChar(raw_char);
        const size_t base = static_cast<size_t>(physical_char_index) * 8U;
        if (is_multicolor) {
            for (size_t row = 0U; row < 8U; ++row) {
                const uint8_t src = _charset[base + row];
                uint8_t dst = 0U;
                for (unsigned int shift = 0U; shift < 8U; shift += 2U) {
                    unsigned int bits = (static_cast<unsigned int>(src) >> shift) & 0x03U;
                    if (bits == multicolor_a) {
                        bits = multicolor_b;
                    } else if (bits == multicolor_b) {
                        bits = multicolor_a;
                    }
                    dst = static_cast<uint8_t>(dst | (bits << shift));
                }
                if (dst != src) {
                    _charset[base + row] = dst;
                    any_changed = true;
                }
            }
        } else if (a_is_fg1 != b_is_fg1) {
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[base + row] = static_cast<uint8_t>(~_charset[base + row]);
            }
            any_changed = true;
        }
    }

    if (any_changed) {
        emit charsetUpdated();
        emit contentsChanged();
    }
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
    return snapshot;
}

void State::_restoreFullAssetSnapshot(const FullAssetSnapshot& snapshot)
{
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

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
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

    if (isArbitraryTileLayout()) {
        for (uint16_t& entry : _tileTable) {
            entry = remap_char_code(entry);
        }
        ++_tileTableRevision;
    } else if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA && _tileProperties.size == QSize(1, 1) && _tileProperties.interleaved == 1) {
        for (MapBuffer& map_buffer : _maps) {
            for (uint16_t& cell : map_buffer) {
                cell = remap_char_code(cell);
            }
        }
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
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
                set.swapTileIndices(static_cast<uint16_t>(tile_a), static_cast<uint16_t>(tile_b));
            }
        }
        if (!_fontKerning.isEmpty()) {
            for (vchar64::KerningPair& pair : _fontKerning.pairs) {
                pair.leftTile = remap_char_code(pair.leftTile);
                pair.rightTile = remap_char_code(pair.rightTile);
            }
            _fontKerning.normalize(total_tiles, _tileProperties.size.width() * 8);
        }
    }

    for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
        cycle.charIndex = remap_char_code(cycle.charIndex);
    }

    const int current_physical_char = effectiveCharIndex(_charIndex);
    if (current_physical_char == char_a) {
        _charIndex = is_extended_color_mode ? ((_charIndex & 0xC0) | char_b) : char_b;
    } else if (current_physical_char == char_b) {
        _charIndex = is_extended_color_mode ? ((_charIndex & 0xC0) | char_a) : char_a;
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
        const int char_limit = activeCharCount();
        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const int char_a = getTileCharIndex(tile_a, x, y);
                const int char_b = getTileCharIndex(tile_b, x, y);
                if (char_a < 0 || char_a >= char_limit || char_b < 0 || char_b >= char_limit) {
                    continue;
                }
                const int physical_char_a = effectiveCharIndex(char_a);
                const int physical_char_b = effectiveCharIndex(char_b);
                if (physical_char_a != physical_char_b) {
                    physical_char_swaps.emplace_back(physical_char_a, physical_char_b);
                }
            }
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
            set.swapTileIndices(static_cast<uint16_t>(pair_a), static_cast<uint16_t>(pair_b));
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
        _fontKerning.normalize(total_tiles, tile_width * 8);
    }

    for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
        animation.sourceTile = remap_tile(animation.sourceTile);
        for (vchar64::TileAnimationFrame& frame : animation.frames) {
            frame.tileIndex = remap_tile(frame.tileIndex);
        }
    }

    for (MapBuffer& map_buffer : _maps) {
        for (uint16_t& cell : map_buffer) {
            cell = remap_tile(cell);
        }
    }

    if (_tileIndex >= 0 && static_cast<size_t>(_tileIndex) < tile_remap.size()) {
        _tileIndex = static_cast<int>(tile_remap[static_cast<size_t>(_tileIndex)]);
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
    emit contentsChanged();
}

void State::_charInsertAt(int char_index)
{
    const bool is_extended_color_mode = isExtendedColorMode();
    const int limit = is_extended_color_mode ? ECM_CHAR_COUNT : activeCharCount();
    const int bank_count = is_extended_color_mode ? 4 : 1;
    if (char_index < 0 || char_index >= limit) {
        return;
    }

    for (int i = limit - 1; i > char_index; --i) {
        const size_t dst = static_cast<size_t>(i) * 8U;
        const size_t src = static_cast<size_t>(i - 1) * 8U;
        std::copy_n(_charset.data() + src, 8U, _charset.data() + dst);
    }
    std::fill_n(_charset.data() + static_cast<size_t>(char_index) * 8U, 8U, uint8_t { 0U });

    ShiftBanksRightForInsert(_charColors, char_index, limit, bank_count, TILE_COLORS_DEFAULT);
    ShiftBanksRightForInsert(_charScreenColors, char_index, limit, bank_count, kDefaultScreenColor);
    if (!_charMaterials.empty()) {
        if (static_cast<int>(_charMaterials.size()) < activeCharCount()) {
            _charMaterials.resize(static_cast<size_t>(activeCharCount()), 0U);
        }
        ShiftBanksRightForInsert(_charMaterials, char_index, limit, bank_count, uint8_t { 0U });
    }

    const auto shift_ref = [&](uint16_t code) -> uint16_t {
        const uint16_t bank = is_extended_color_mode ? static_cast<uint16_t>(code & 0xC0U) : uint16_t { 0U };
        const int physical_char_index = is_extended_color_mode
            ? static_cast<int>(code & 0x3FU)
            : static_cast<int>(code);
        if (physical_char_index >= char_index && physical_char_index < limit - 1) {
            return static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_index + 1));
        }
        return code;
    };

    if (isArbitraryTileLayout()) {
        for (uint16_t& entry : _tileTable) {
            entry = shift_ref(entry);
        }
        ++_tileTableRevision;
    } else if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA && _tileProperties.size == QSize(1, 1) && _tileProperties.interleaved == 1) {
        for (MapBuffer& map_buffer : _maps) {
            for (uint16_t& cell : map_buffer) {
                cell = shift_ref(cell);
            }
        }
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
            animation.sourceTile = shift_ref(animation.sourceTile);
            for (vchar64::TileAnimationFrame& frame : animation.frames) {
                frame.tileIndex = shift_ref(frame.tileIndex);
            }
        }
        const int total_tiles = maxTiles();
        ShiftBanksRightForInsert(_tileColors, char_index, limit, bank_count, TILE_COLORS_DEFAULT);
        ShiftBanksRightForInsert(_tileScreenColors, char_index, limit, bank_count, kDefaultScreenColor);
        if (!_tileTags.empty()) {
            if (static_cast<int>(_tileTags.size()) < total_tiles) {
                _tileTags.resize(static_cast<size_t>(total_tiles), 0U);
            }
            ShiftBanksRightForInsert(_tileTags, char_index, limit, bank_count, uint8_t { 0U });
            if (!hasNonDefaultTileTags()) {
                _tileTags.clear();
            }
        }
        if (!_tileNames.empty()) {
            if (static_cast<int>(_tileNames.size()) < total_tiles) {
                _tileNames.resize(static_cast<size_t>(total_tiles));
            }
            ShiftBanksRightForInsert(_tileNames, char_index, limit, bank_count, QString());
            if (!hasNonDefaultTileNames()) {
                _tileNames.clear();
            }
        }
        if (!_fontKerning.isEmpty()) {
            std::vector<int> new_to_old(static_cast<size_t>(total_tiles), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int i = 0; i < char_index; ++i) {
                    new_to_old[static_cast<size_t>(bank_offset + i)] = bank_offset + i;
                }
                for (int i = char_index + 1; i < limit; ++i) {
                    new_to_old[static_cast<size_t>(bank_offset + i)] = bank_offset + i - 1;
                }
            }
            _fontKerning.remapTilesFromSurvivors(new_to_old, total_tiles, _tileProperties.size.width() * 8);
        }
        if (!_terrainSets.empty()) {
            std::vector<int> old_to_new(static_cast<size_t>(total_tiles), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int i = 0; i < char_index; ++i) {
                    old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i;
                }
                for (int i = char_index; i < limit - 1; ++i) {
                    old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i + 1;
                }
            }
            for (vchar64::TerrainSet& terrain_set : _terrainSets) {
                terrain_set.remapTileIndices(old_to_new);
            }
        }
    }

    for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
        cycle.charIndex = shift_ref(cycle.charIndex);
    }

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit fontKerningUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit contentsChanged();
}

void State::_charDeleteAt(int char_index)
{
    const bool is_extended_color_mode = isExtendedColorMode();
    const int limit = is_extended_color_mode ? ECM_CHAR_COUNT : activeCharCount();
    const int bank_count = is_extended_color_mode ? 4 : 1;
    if (char_index < 0 || char_index >= limit) {
        return;
    }

    for (int i = char_index; i < limit - 1; ++i) {
        const size_t dst = static_cast<size_t>(i) * 8U;
        const size_t src = static_cast<size_t>(i + 1) * 8U;
        std::copy_n(_charset.data() + src, 8U, _charset.data() + dst);
    }
    std::fill_n(_charset.data() + static_cast<size_t>(limit - 1) * 8U, 8U, uint8_t { 0U });

    ShiftBanksLeftForDelete(_charColors, char_index, limit, bank_count, TILE_COLORS_DEFAULT);
    ShiftBanksLeftForDelete(_charScreenColors, char_index, limit, bank_count, kDefaultScreenColor);
    if (!_charMaterials.empty()) {
        if (static_cast<int>(_charMaterials.size()) < activeCharCount()) {
            _charMaterials.resize(static_cast<size_t>(activeCharCount()), 0U);
        }
        ShiftBanksLeftForDelete(_charMaterials, char_index, limit, bank_count, uint8_t { 0U });
    }

    const auto shift_ref = [&](uint16_t code) -> uint16_t {
        const uint16_t bank = is_extended_color_mode ? static_cast<uint16_t>(code & 0xC0U) : uint16_t { 0U };
        const int physical_char_index = is_extended_color_mode
            ? static_cast<int>(code & 0x3FU)
            : static_cast<int>(code);
        if (physical_char_index == char_index) {
            return bank;
        }
        if (physical_char_index > char_index && physical_char_index < limit) {
            return static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_index - 1));
        }
        return code;
    };

    if (isArbitraryTileLayout()) {
        for (uint16_t& entry : _tileTable) {
            entry = shift_ref(entry);
        }
        ++_tileTableRevision;
    } else if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA && _tileProperties.size == QSize(1, 1) && _tileProperties.interleaved == 1) {
        for (MapBuffer& map_buffer : _maps) {
            for (uint16_t& cell : map_buffer) {
                cell = shift_ref(cell);
            }
        }
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
            animation.sourceTile = shift_ref(animation.sourceTile);
            for (vchar64::TileAnimationFrame& frame : animation.frames) {
                frame.tileIndex = shift_ref(frame.tileIndex);
            }
        }
        const int total_tiles = maxTiles();
        ShiftBanksLeftForDelete(_tileColors, char_index, limit, bank_count, TILE_COLORS_DEFAULT);
        ShiftBanksLeftForDelete(_tileScreenColors, char_index, limit, bank_count, kDefaultScreenColor);
        if (!_tileTags.empty()) {
            if (static_cast<int>(_tileTags.size()) < total_tiles) {
                _tileTags.resize(static_cast<size_t>(total_tiles), 0U);
            }
            ShiftBanksLeftForDelete(_tileTags, char_index, limit, bank_count, uint8_t { 0U });
            if (!hasNonDefaultTileTags()) {
                _tileTags.clear();
            }
        }
        if (!_tileNames.empty()) {
            if (static_cast<int>(_tileNames.size()) < total_tiles) {
                _tileNames.resize(static_cast<size_t>(total_tiles));
            }
            ShiftBanksLeftForDelete(_tileNames, char_index, limit, bank_count, QString());
            if (!hasNonDefaultTileNames()) {
                _tileNames.clear();
            }
        }
        if (!_fontKerning.isEmpty()) {
            std::vector<int> new_to_old(static_cast<size_t>(total_tiles), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int i = 0; i < char_index; ++i) {
                    new_to_old[static_cast<size_t>(bank_offset + i)] = bank_offset + i;
                }
                for (int i = char_index; i < limit - 1; ++i) {
                    new_to_old[static_cast<size_t>(bank_offset + i)] = bank_offset + i + 1;
                }
            }
            _fontKerning.remapTilesFromSurvivors(new_to_old, total_tiles, _tileProperties.size.width() * 8);
        }
        if (!_terrainSets.empty()) {
            std::vector<int> old_to_new(static_cast<size_t>(total_tiles), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int i = 0; i < char_index; ++i) {
                    old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i;
                }
                for (int i = char_index + 1; i < limit; ++i) {
                    old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i - 1;
                }
            }
            for (vchar64::TerrainSet& terrain_set : _terrainSets) {
                terrain_set.remapTileIndices(old_to_new);
            }
        }
    }

    for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
        cycle.charIndex = shift_ref(cycle.charIndex);
    }

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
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
    const int max_tiles = maxTiles();
    for (vchar64::TerrainSet& set : _terrainSets) {
        set.clampTileIndices(max_tiles);
    }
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
    if (active < _screenColorMaps.size()) {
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

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_restoreSingleMap(
    int map_index,
    const QSize& map_size,
    const MapBuffer& map_cells,
    const ColorMapBuffer& color_cells,
    const ScreenColorMapBuffer* screen_color_cells,
    const vchar64::MapEntityLayer& entity_layer)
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
    if (_mapIndex == map_index) {
        _mapSize = map_size;
    }

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_restoreMapsVariable(
    const std::vector<MapBuffer>& maps,
    const std::vector<ColorMapBuffer>& color_maps,
    const std::vector<QSize>& map_sizes,
    const std::vector<ScreenColorMapBuffer>* screen_color_maps,
    const std::vector<vchar64::MapEntityLayer>& entity_layers)
{
    if (maps.empty() || maps.size() != color_maps.size() || maps.size() != map_sizes.size()) {
        return;
    }
    _maps = maps;
    _colorMaps = color_maps;
    _mapSizes = map_sizes;
    _mapNames.resize(_maps.size());
    _mapColorOverrides.resize(_maps.size());
    _mapEntityLayers = entity_layers;
    _mapEntityLayers.resize(_maps.size());
    if (screen_color_maps != nullptr) {
        _screenColorMaps = *screen_color_maps;
    }
    _mapIndex = std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1);
    _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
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

void State::_setFlexiGrid(const FlexiGridConfig& config)
{
    _flexiGrid = config;
    emit flexiGridUpdated();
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
    snapshot.charColors = _charColors;
    snapshot.foregroundColorMode = _foregroundColorMode;
    snapshot.maps = _maps;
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

    const bool tile_colors_changed = (_tileColors != snapshot.tileColors);
    const bool char_colors_changed = (_charColors != snapshot.charColors);
    const bool foreground_mode_changed = (_foregroundColorMode != snapshot.foregroundColorMode);
    const bool terrain_sets_changed = (_terrainSets != snapshot.terrainSets);
    const bool animations_changed = (_animationSet != snapshot.animationSet);
    _tileColors = snapshot.tileColors;
    _charColors = snapshot.charColors;
    _foregroundColorMode = snapshot.foregroundColorMode;
    _terrainSets = snapshot.terrainSets;
    _animationSet = snapshot.animationSet;

    _restoreTileProperties(
        snapshot.tileProperties,
        snapshot.tileTable,
        snapshot.maps,
        &snapshot.fontKerning,
        &snapshot.tileTags,
        &snapshot.tileNames);

    const int limit = maxTiles();
    const int clamped_tile = std::clamp(snapshot.tileIndex, 0, std::max(0, limit - 1));
    if (clamped_tile != _tileIndex) {
        _setTileIndex(clamped_tile);
    }

    if (tile_colors_changed || foreground_mode_changed) {
        emit colorPropertiesUpdated(PEN_FOREGROUND);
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
    const int max_tile = std::max(0, maxTiles() - 1);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = !_screenColorMaps.empty()
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;

    bool any_written = false;
    for (const MapCellEdit& edit : edits) {
        if (!isValidMapCoord(edit.coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(edit.coord.x(), edit.coord.y(), map_width);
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
    ScreenColorMapBuffer* const active_screen_map = !_screenColorMaps.empty()
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;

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

void State::_cropMaps(const QRect& region)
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

    if (hasUniformMapSizes()) {
        for (MapBuffer& plane : _maps) {
            crop_single(plane);
        }
        for (ColorMapBuffer& plane : _colorMaps) {
            crop_single(plane);
        }
        for (ScreenColorMapBuffer& plane : _screenColorMaps) {
            crop_single(plane);
        }
        _mapSizes.assign(_maps.size(), cropped_size);
        for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
            layer.cropToRect(clipped);
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        crop_single(_maps[active]);
        crop_single(_colorMaps[active]);
        if (active < _screenColorMaps.size()) {
            crop_single(_screenColorMaps[active]);
        }
        if (active < _mapSizes.size()) {
            _mapSizes[active] = cropped_size;
        }
        if (active < _mapEntityLayers.size()) {
            _mapEntityLayers[active].cropToRect(clipped);
        }
    }
    _mapSize = cropped_size;

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_tileRotate(int tile_index)
{
    if (!canRotateTile(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const CharGlyph src = getCharFromTile(tile_index, x, y);
            CharGlyph rotated { };

            for (unsigned int row = 0U; row < 8U; ++row) {
                for (unsigned int col = 0U; col < 8U; ++col) {
                    if ((src[row] & static_cast<uint8_t>(1U << (7U - col))) != 0U) {
                        rotated[col] = static_cast<uint8_t>(
                            rotated[col] | static_cast<uint8_t>(1U << row));
                    }
                }
            }

            setCharForTile(tile_index, x, y, rotated);
        }
    }

    if (tile_width > 1) {
        std::vector<CharGlyph> rotated_chars(static_cast<size_t>(tile_width * tile_height));

        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const size_t dst_index = static_cast<size_t>((tile_width - 1 - y) + x * tile_width);
                rotated_chars[dst_index] = getCharFromTile(tile_index, x, y);
            }
        }

        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const size_t src_index = static_cast<size_t>(x + y * tile_width);
                setCharForTile(tile_index, x, y, rotated_chars[src_index]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftLeft(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    const int shift_passes = shouldBeDisplayedInMulticolor2(tile_index) ? 2 : 1;

    for (int pass = 0; pass < shift_passes; ++pass) {
        for (int y = 0; y < tile_height; ++y) {
            for (size_t row = 0U; row < 8U; ++row) {
                uint8_t left_bit = 0U;
                uint8_t prev_left_bit = 0U;
                int rightmost_valid_char = -1;

                for (int x = tile_width - 1; x >= 0; --x) {
                    const int char_index = getTileCharIndex(tile_index, x, y);
                    if (char_index < 0 || char_index >= char_limit) {
                        continue;
                    }
                    if (rightmost_valid_char < 0) {
                        rightmost_valid_char = char_index;
                    }
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(char_index)) * 8U + row];
                    left_bit = static_cast<uint8_t>((static_cast<unsigned int>(cell) >> 7U) & 0x01U);
                    cell = static_cast<uint8_t>(
                        ((static_cast<unsigned int>(cell) << 1U) & 0xFEU)
                        | static_cast<unsigned int>(prev_left_bit));
                    prev_left_bit = left_bit;
                }

                // Wrap into the actual rightmost valid cell so partial Formulaic rows
                // (W * H > activeCharCount()) stay cyclic and lossless under Undo/Redo.
                if (rightmost_valid_char >= 0) {
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(rightmost_valid_char)) * 8U + row];
                    cell = static_cast<uint8_t>(
                        (static_cast<unsigned int>(cell) & 0xFEU)
                        | static_cast<unsigned int>(left_bit));
                }
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftRight(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    const int shift_passes = shouldBeDisplayedInMulticolor2(tile_index) ? 2 : 1;

    for (int pass = 0; pass < shift_passes; ++pass) {
        for (int y = 0; y < tile_height; ++y) {
            for (size_t row = 0U; row < 8U; ++row) {
                uint8_t right_bit = 0U;
                uint8_t prev_right_bit = 0U;
                int leftmost_valid_char = -1;

                for (int x = 0; x < tile_width; ++x) {
                    const int char_index = getTileCharIndex(tile_index, x, y);
                    if (char_index < 0 || char_index >= char_limit) {
                        continue;
                    }
                    if (leftmost_valid_char < 0) {
                        leftmost_valid_char = char_index;
                    }
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(char_index)) * 8U + row];
                    right_bit = static_cast<uint8_t>(static_cast<unsigned int>(cell) & 0x01U);
                    cell = static_cast<uint8_t>(
                        ((static_cast<unsigned int>(cell) >> 1U) & 0x7FU)
                        | (static_cast<unsigned int>(prev_right_bit) << 7U));
                    prev_right_bit = right_bit;
                }

                // Wrap into the actual leftmost valid cell so _tileShiftRight is the
                // exact mathematical inverse of _tileShiftLeft for lossless Undo/Redo.
                if (leftmost_valid_char >= 0) {
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(leftmost_valid_char)) * 8U + row];
                    cell = static_cast<uint8_t>(
                        (static_cast<unsigned int>(cell) & 0x7FU)
                        | (static_cast<unsigned int>(right_bit) << 7U));
                }
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftUp(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int x = 0; x < tile_width; ++x) {
        uint8_t prev_top_byte = 0U;
        int bottommost_valid_char = -1;

        for (int y = tile_height - 1; y >= 0; --y) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            if (bottommost_valid_char < 0) {
                bottommost_valid_char = char_index;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            const uint8_t top_byte = _charset[char_base];

            for (size_t row = 0U; row < 7U; ++row) {
                _charset[char_base + row] = _charset[char_base + row + 1U];
            }

            _charset[char_base + 7U] = prev_top_byte;
            prev_top_byte = top_byte;
        }

        // Wrap into the actual bottommost valid cell so partial Formulaic columns
        // (W * H > activeCharCount()) stay cyclic and lossless under Undo/Redo.
        if (bottommost_valid_char >= 0) {
            _charset[static_cast<size_t>(effectiveCharIndex(bottommost_valid_char)) * 8U + 7U] = prev_top_byte;
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftDown(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int x = 0; x < tile_width; ++x) {
        uint8_t prev_bottom_byte = 0U;
        int topmost_valid_char = -1;

        for (int y = 0; y < tile_height; ++y) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            if (topmost_valid_char < 0) {
                topmost_valid_char = char_index;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            const uint8_t bottom_byte = _charset[char_base + 7U];

            for (size_t row = 7U; row > 0U; --row) {
                _charset[char_base + row] = _charset[char_base + row - 1U];
            }

            _charset[char_base] = prev_bottom_byte;
            prev_bottom_byte = bottom_byte;
        }

        // Wrap into the actual topmost valid cell so _tileShiftDown is the
        // exact mathematical inverse of _tileShiftUp for lossless Undo/Redo.
        if (topmost_valid_char >= 0) {
            _charset[static_cast<size_t>(effectiveCharIndex(topmost_valid_char)) * 8U] = prev_bottom_byte;
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_applyTilePoints(int tile_index, const QList<QPoint>& points, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }

    bool any_changed = false;
    const bool is_ecm = isExtendedColorMode();

    for (const QPoint& position : points) {
        if (WriteTilePixelPen(
                *this,
                _charset,
                tile_index,
                position,
                pen,
                is_ecm)) {
            any_changed = true;
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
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

void State::_setCharacterMode(CharacterMode mode)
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

    if (!was_bitmap && now_bitmap) {
        // 2D Charset Sheet layouts are invalid in Bitmap modes; materialize the
        // exact 2D sheet mapping into an Arbitrary tile table so tiles and maps
        // stay intact and persist cleanly (SetCharacterModeCommand snapshots
        // the prior layout for lossless undo).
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
            ? PackScreenColor(_penColors[PEN_FOREGROUND], _penColors[PEN_BACKGROUND])
            : PackScreenColor(_penColors[PEN_MULTICOLOR1], _penColors[PEN_MULTICOLOR2]);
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
        _screenColorMaps.clear();
        _screenColorMaps.reserve(_maps.size());
        for (const MapBuffer& map_buffer : _maps) {
            _screenColorMaps.emplace_back(map_buffer.size(), init_screen);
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
        _screenColorMaps.clear();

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
        map_changed = ClampMapsToMaxTiles(_maps, limit);
        if (_fontKerning.enabled) {
            const vchar64::FontKerningTable before_kerning = _fontKerning;
            _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
            kerning_changed = (_fontKerning != before_kerning);
        }
        if (!_terrainSets.empty()) {
            const std::vector<vchar64::TerrainSet> before_terrains = _terrainSets;
            for (vchar64::TerrainSet& terrain_set : _terrainSets) {
                terrain_set.clampTileIndices(limit);
            }
            terrains_changed = (_terrainSets != before_terrains);
        }
        const bool tile_anims_clamped = ClampTileAnimations(_animationSet, limit);
        const bool char_cycles_clamped = ClampCharCycleAnimations(_animationSet, activeCharCount());
        animations_changed = tile_anims_clamped || char_cycles_clamped;

        _tileIndex = std::clamp(_tileIndex, 0, limit - 1);
        _charIndex = std::clamp(_charIndex, 0, activeCharCount() - 1);
        layout_or_buffers_changed = true;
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
    if (map_changed || layout_or_buffers_changed) {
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

void State::_setForegroundColorMode(ForegroundColorMode mode)
{
    if (_foregroundColorMode == mode) {
        return;
    }
    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);
    _foregroundColorMode = mode;
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);

    emit colorPropertiesUpdated(PEN_FOREGROUND);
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
    std::vector<uint16_t> new_table = vchar64::materializeArbitraryTileTable(*this, properties);
    _tileProperties = properties;
    _tileTable = std::move(new_table);
    ++_tileTableRevision;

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
    bool any_map_clamped = false;
    if (was_arbitrary || isArbitraryTileLayout()) {
        any_map_clamped = ClampMapsToMaxTiles(_maps, limit);
    }

    bool kerning_changed = false;
    if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(limit, _tileProperties.size.width() * 8);
        kerning_changed = (_fontKerning != before_kerning);
    }
    const bool terrain_sets_changed = ClampTerrainSetsToMaxTiles(_terrainSets, limit);
    const bool animations_changed = ClampTileAnimations(_animationSet, limit);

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
    if (any_map_clamped) {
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
    normalized.normalize(maxTiles(), _tileProperties.size.width() * 8);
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
    if (!_screenColorMaps.empty()) {
        ResizeMapPlanesVariable(_screenColorMaps, _mapSizes, _mapSize, map_size, kDefaultScreenColor);
    }
    _mapSizes.assign(_maps.size(), map_size);
    _mapSize = map_size;
    for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
        layer.clampToMapSize(map_size);
    }

    emit mapSizeUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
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
    if (screen_color_cells != nullptr
        && !_screenColorMaps.empty()
        && screen_color_cells->size() == expected_cells) {
        const size_t active_map_index = static_cast<size_t>(
            std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1));
        _screenColorMaps[active_map_index] = *screen_color_cells;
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
    const uint16_t fill_value = static_cast<uint16_t>(std::clamp(tile_index, 0, maxTiles() - 1));
    MapBuffer& active_map = _currentMap();
    std::fill(active_map.begin(), active_map.end(), fill_value);
    if (apply_color) {
        const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
        ColorMapBuffer& active_color_map = _currentColorMap();
        std::fill(active_color_map.begin(), active_color_map.end(), masked_color);
    }
    if (apply_screen_color && !_screenColorMaps.empty()) {
        const size_t active_map_index = static_cast<size_t>(
            std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1));
        ScreenColorMapBuffer& active_screen_map = _screenColorMaps[active_map_index];
        std::fill(active_screen_map.begin(), active_screen_map.end(), screen_color);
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
    if (_screenColorMaps.empty() || nibble_mask == 0U) {
        return;
    }
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int map_width = _mapSize.width();
    const size_t active_map_index = static_cast<size_t>(
        std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1));
    ScreenColorMapBuffer& active_screen_map = _screenColorMaps[active_map_index];
    const uint8_t inverted_mask = static_cast<uint8_t>(~static_cast<unsigned int>(nibble_mask) & 0xFFU);
    const uint8_t masked_value = static_cast<uint8_t>(screen_color & nibble_mask);
    bool any_changed = false;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            uint8_t& cell = active_screen_map[row_base + static_cast<size_t>(x)];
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
    const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = (apply_screen_color && !_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;
    for (const QPoint& coord : coords) {
        if (!isValidMapCoord(coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(coord.x(), coord.y(), map_width);
        active_map[cell_index] = tile_index;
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
    const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = (apply_screen_color && !_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;
    for (const QPoint& coord : coords) {
        if (!isValidMapCoord(coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(coord.x(), coord.y(), map_width);
        active_map[cell_index] = replacement_tile;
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
    const uint8_t masked_color = static_cast<uint8_t>(color_value & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = (apply_screen_color && !_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        std::fill_n(active_map.data() + row_base, static_cast<size_t>(clipped.width()), value);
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

    const int tile_limit = std::max(1, maxTiles());
    const int map_width = _mapSize.width();
    const uint8_t masked_color = static_cast<uint8_t>(color_value & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = (apply_screen_color && !_screenColorMaps.empty())
        ? &_screenColorMaps[static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_screenColorMaps.size()) - 1))]
        : nullptr;

    int step = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const size_t linear = MapLinearIndex(x, y, map_width);
            active_map[linear] = static_cast<uint16_t>((static_cast<int>(start_tile_index) + step) % tile_limit);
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
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const QSize new_size(_mapSize.width(), _mapSize.height() + 1);
    const bool can_resize = uniform_maps ? canResizeMapsTo(new_size) : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int clamped_row = std::clamp(row, 0, _mapSize.height());
    if (uniform_maps) {
        for (MapBuffer& map_buffer : _maps) {
            InsertPlaneRow(map_buffer, _mapSize.width(), clamped_row, static_cast<uint16_t>(0U));
        }
        for (ColorMapBuffer& color_buffer : _colorMaps) {
            InsertPlaneRow(color_buffer, _mapSize.width(), clamped_row, TILE_COLORS_DEFAULT);
        }
        for (ScreenColorMapBuffer& screen_color_buffer : _screenColorMaps) {
            InsertPlaneRow(screen_color_buffer, _mapSize.width(), clamped_row, kDefaultScreenColor);
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
            ShiftEntityLayerOnRowInsert(layer, clamped_row, new_size);
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        InsertPlaneRow(_maps[active], _mapSize.width(), clamped_row, static_cast<uint16_t>(0U));
        if (active < _colorMaps.size()) {
            InsertPlaneRow(_colorMaps[active], _mapSize.width(), clamped_row, TILE_COLORS_DEFAULT);
        }
        if (active < _screenColorMaps.size()) {
            InsertPlaneRow(_screenColorMaps[active], _mapSize.width(), clamped_row, kDefaultScreenColor);
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            ShiftEntityLayerOnRowInsert(_mapEntityLayers[active], clamped_row, new_size);
        }
    }
    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_deleteMapRow(
    int row,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers)
{
    if (_mapSize.height() <= 1) {
        return;
    }
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const int clamped_row = std::clamp(row, 0, _mapSize.height() - 1);
    const QSize new_size(_mapSize.width(), _mapSize.height() - 1);
    if (uniform_maps) {
        for (MapBuffer& map_buffer : _maps) {
            DeletePlaneRow(map_buffer, _mapSize.width(), clamped_row);
        }
        for (ColorMapBuffer& color_buffer : _colorMaps) {
            DeletePlaneRow(color_buffer, _mapSize.width(), clamped_row);
        }
        for (ScreenColorMapBuffer& screen_color_buffer : _screenColorMaps) {
            DeletePlaneRow(screen_color_buffer, _mapSize.width(), clamped_row);
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        if (restore_entity_layers != nullptr && restore_entity_layers->size() == _mapEntityLayers.size()) {
            _mapEntityLayers = *restore_entity_layers;
        } else {
            for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
                ShiftEntityLayerOnRowDelete(layer, clamped_row, new_size);
            }
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        DeletePlaneRow(_maps[active], _mapSize.width(), clamped_row);
        if (active < _colorMaps.size()) {
            DeletePlaneRow(_colorMaps[active], _mapSize.width(), clamped_row);
        }
        if (active < _screenColorMaps.size()) {
            DeletePlaneRow(_screenColorMaps[active], _mapSize.width(), clamped_row);
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            if (restore_entity_layers != nullptr && !restore_entity_layers->empty()) {
                _mapEntityLayers[active] = (*restore_entity_layers)[0];
            } else {
                ShiftEntityLayerOnRowDelete(_mapEntityLayers[active], clamped_row, new_size);
            }
        }
    }
    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_restoreMapRow(
    int row,
    const std::vector<MapBuffer>& rows,
    const std::vector<ColorMapBuffer>& color_rows,
    const std::vector<ScreenColorMapBuffer>& screen_rows,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers)
{
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const QSize new_size(_mapSize.width(), _mapSize.height() + 1);
    const bool can_resize = uniform_maps ? canResizeMapsTo(new_size) : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int width = _mapSize.width();
    const int clamped_row = std::clamp(row, 0, _mapSize.height());
    const size_t row_offset = static_cast<size_t>(clamped_row) * static_cast<size_t>(width);

    if (uniform_maps) {
        for (size_t i = 0U; i < _maps.size(); ++i) {
            InsertPlaneRow(_maps[i], width, clamped_row, static_cast<uint16_t>(0U));
            if (i < rows.size() && rows[i].size() == static_cast<size_t>(width)) {
                std::copy_n(rows[i].data(), static_cast<size_t>(width), _maps[i].data() + row_offset);
            }
        }
        for (size_t i = 0U; i < _colorMaps.size(); ++i) {
            InsertPlaneRow(_colorMaps[i], width, clamped_row, TILE_COLORS_DEFAULT);
            if (i < color_rows.size() && color_rows[i].size() == static_cast<size_t>(width)) {
                std::copy_n(color_rows[i].data(), static_cast<size_t>(width), _colorMaps[i].data() + row_offset);
            }
        }
        for (size_t i = 0U; i < _screenColorMaps.size(); ++i) {
            InsertPlaneRow(_screenColorMaps[i], width, clamped_row, kDefaultScreenColor);
            if (i < screen_rows.size() && screen_rows[i].size() == static_cast<size_t>(width)) {
                std::copy_n(screen_rows[i].data(), static_cast<size_t>(width), _screenColorMaps[i].data() + row_offset);
            }
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        if (restore_entity_layers != nullptr && restore_entity_layers->size() == _mapEntityLayers.size()) {
            _mapEntityLayers = *restore_entity_layers;
        } else {
            for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
                ShiftEntityLayerOnRowInsert(layer, clamped_row, new_size);
            }
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        InsertPlaneRow(_maps[active], width, clamped_row, static_cast<uint16_t>(0U));
        if (!rows.empty() && rows[0].size() == static_cast<size_t>(width)) {
            std::copy_n(rows[0].data(), static_cast<size_t>(width), _maps[active].data() + row_offset);
        }
        if (active < _colorMaps.size()) {
            InsertPlaneRow(_colorMaps[active], width, clamped_row, TILE_COLORS_DEFAULT);
            if (!color_rows.empty() && color_rows[0].size() == static_cast<size_t>(width)) {
                std::copy_n(color_rows[0].data(), static_cast<size_t>(width), _colorMaps[active].data() + row_offset);
            }
        }
        if (active < _screenColorMaps.size()) {
            InsertPlaneRow(_screenColorMaps[active], width, clamped_row, kDefaultScreenColor);
            if (!screen_rows.empty() && screen_rows[0].size() == static_cast<size_t>(width)) {
                std::copy_n(screen_rows[0].data(), static_cast<size_t>(width), _screenColorMaps[active].data() + row_offset);
            }
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            if (restore_entity_layers != nullptr && !restore_entity_layers->empty()) {
                _mapEntityLayers[active] = (*restore_entity_layers)[0];
            } else {
                ShiftEntityLayerOnRowInsert(_mapEntityLayers[active], clamped_row, new_size);
            }
        }
    }

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_insertMapColumn(int col, bool single_map_only)
{
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const QSize new_size(_mapSize.width() + 1, _mapSize.height());
    const bool can_resize = uniform_maps ? canResizeMapsTo(new_size) : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int clamped_col = std::clamp(col, 0, _mapSize.width());
    if (uniform_maps) {
        for (MapBuffer& map_buffer : _maps) {
            InsertPlaneColumn(map_buffer, _mapSize.width(), _mapSize.height(), clamped_col, static_cast<uint16_t>(0U));
        }
        for (ColorMapBuffer& color_buffer : _colorMaps) {
            InsertPlaneColumn(color_buffer, _mapSize.width(), _mapSize.height(), clamped_col, TILE_COLORS_DEFAULT);
        }
        for (ScreenColorMapBuffer& screen_color_buffer : _screenColorMaps) {
            InsertPlaneColumn(screen_color_buffer, _mapSize.width(), _mapSize.height(), clamped_col, kDefaultScreenColor);
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
            ShiftEntityLayerOnColumnInsert(layer, clamped_col, new_size);
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        InsertPlaneColumn(_maps[active], _mapSize.width(), _mapSize.height(), clamped_col, static_cast<uint16_t>(0U));
        if (active < _colorMaps.size()) {
            InsertPlaneColumn(_colorMaps[active], _mapSize.width(), _mapSize.height(), clamped_col, TILE_COLORS_DEFAULT);
        }
        if (active < _screenColorMaps.size()) {
            InsertPlaneColumn(_screenColorMaps[active], _mapSize.width(), _mapSize.height(), clamped_col, kDefaultScreenColor);
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            ShiftEntityLayerOnColumnInsert(_mapEntityLayers[active], clamped_col, new_size);
        }
    }
    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_deleteMapColumn(
    int col,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers)
{
    if (_mapSize.width() <= 1) {
        return;
    }
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const int clamped_col = std::clamp(col, 0, _mapSize.width() - 1);
    const QSize new_size(_mapSize.width() - 1, _mapSize.height());
    if (uniform_maps) {
        for (MapBuffer& map_buffer : _maps) {
            DeletePlaneColumn(map_buffer, _mapSize.width(), _mapSize.height(), clamped_col);
        }
        for (ColorMapBuffer& color_buffer : _colorMaps) {
            DeletePlaneColumn(color_buffer, _mapSize.width(), _mapSize.height(), clamped_col);
        }
        for (ScreenColorMapBuffer& screen_color_buffer : _screenColorMaps) {
            DeletePlaneColumn(screen_color_buffer, _mapSize.width(), _mapSize.height(), clamped_col);
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        if (restore_entity_layers != nullptr && restore_entity_layers->size() == _mapEntityLayers.size()) {
            _mapEntityLayers = *restore_entity_layers;
        } else {
            for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
                ShiftEntityLayerOnColumnDelete(layer, clamped_col, new_size);
            }
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        DeletePlaneColumn(_maps[active], _mapSize.width(), _mapSize.height(), clamped_col);
        if (active < _colorMaps.size()) {
            DeletePlaneColumn(_colorMaps[active], _mapSize.width(), _mapSize.height(), clamped_col);
        }
        if (active < _screenColorMaps.size()) {
            DeletePlaneColumn(_screenColorMaps[active], _mapSize.width(), _mapSize.height(), clamped_col);
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            if (restore_entity_layers != nullptr && !restore_entity_layers->empty()) {
                _mapEntityLayers[active] = (*restore_entity_layers)[0];
            } else {
                ShiftEntityLayerOnColumnDelete(_mapEntityLayers[active], clamped_col, new_size);
            }
        }
    }
    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_restoreMapColumn(
    int col,
    const std::vector<MapBuffer>& cols,
    const std::vector<ColorMapBuffer>& color_cols,
    const std::vector<ScreenColorMapBuffer>& screen_cols,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers)
{
    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const QSize new_size(_mapSize.width() + 1, _mapSize.height());
    const bool can_resize = uniform_maps ? canResizeMapsTo(new_size) : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int height = _mapSize.height();
    const int new_width = new_size.width();
    const int clamped_col = std::clamp(col, 0, _mapSize.width());

    if (uniform_maps) {
        for (size_t i = 0U; i < _maps.size(); ++i) {
            InsertPlaneColumn(_maps[i], _mapSize.width(), height, clamped_col, static_cast<uint16_t>(0U));
            if (i < cols.size() && cols[i].size() == static_cast<size_t>(height)) {
                for (int row = 0; row < height; ++row) {
                    _maps[i][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = cols[i][static_cast<size_t>(row)];
                }
            }
        }
        for (size_t i = 0U; i < _colorMaps.size(); ++i) {
            InsertPlaneColumn(_colorMaps[i], _mapSize.width(), height, clamped_col, TILE_COLORS_DEFAULT);
            if (i < color_cols.size() && color_cols[i].size() == static_cast<size_t>(height)) {
                for (int row = 0; row < height; ++row) {
                    _colorMaps[i][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = color_cols[i][static_cast<size_t>(row)];
                }
            }
        }
        for (size_t i = 0U; i < _screenColorMaps.size(); ++i) {
            InsertPlaneColumn(_screenColorMaps[i], _mapSize.width(), height, clamped_col, kDefaultScreenColor);
            if (i < screen_cols.size() && screen_cols[i].size() == static_cast<size_t>(height)) {
                for (int row = 0; row < height; ++row) {
                    _screenColorMaps[i][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = screen_cols[i][static_cast<size_t>(row)];
                }
            }
        }
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
        if (restore_entity_layers != nullptr && restore_entity_layers->size() == _mapEntityLayers.size()) {
            _mapEntityLayers = *restore_entity_layers;
        } else {
            for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
                ShiftEntityLayerOnColumnInsert(layer, clamped_col, new_size);
            }
        }
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        InsertPlaneColumn(_maps[active], _mapSize.width(), height, clamped_col, static_cast<uint16_t>(0U));
        if (!cols.empty() && cols[0].size() == static_cast<size_t>(height)) {
            for (int row = 0; row < height; ++row) {
                _maps[active][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = cols[0][static_cast<size_t>(row)];
            }
        }
        if (active < _colorMaps.size()) {
            InsertPlaneColumn(_colorMaps[active], _mapSize.width(), height, clamped_col, TILE_COLORS_DEFAULT);
            if (!color_cols.empty() && color_cols[0].size() == static_cast<size_t>(height)) {
                for (int row = 0; row < height; ++row) {
                    _colorMaps[active][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = color_cols[0][static_cast<size_t>(row)];
                }
            }
        }
        if (active < _screenColorMaps.size()) {
            InsertPlaneColumn(_screenColorMaps[active], _mapSize.width(), height, clamped_col, kDefaultScreenColor);
            if (!screen_cols.empty() && screen_cols[0].size() == static_cast<size_t>(height)) {
                for (int row = 0; row < height; ++row) {
                    _screenColorMaps[active][static_cast<size_t>(row) * static_cast<size_t>(new_width) + static_cast<size_t>(clamped_col)] = screen_cols[0][static_cast<size_t>(row)];
                }
            }
        }
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
        if (active < _mapEntityLayers.size()) {
            if (restore_entity_layers != nullptr && !restore_entity_layers->empty()) {
                _mapEntityLayers[active] = (*restore_entity_layers)[0];
            } else {
                ShiftEntityLayerOnColumnInsert(_mapEntityLayers[active], clamped_col, new_size);
            }
        }
    }

    emit mapSizeUpdated();
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}
