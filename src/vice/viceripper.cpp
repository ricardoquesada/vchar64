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

#include "vice/viceripper.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRect>
#include <QSize>
#include <QString>
#include <QtGlobal>

#include "core/result.h"
#include "state.h"
#include "vice/vicesnapshot.h"

namespace {

constexpr int kBitmapScreenCells = 1000;
constexpr uint16_t kMaxAlignedCharsetAddress = 0xF800U;
constexpr uint16_t kMaxAlignedBitmapAddress = 0xE000U;
constexpr uint16_t kMaxAlignedScreenAddress = 0xFC00U;

// Clamps `raw_size` to the maximum number of cells that fit inside a single
// 64 KiB C64 RAM bank (65,536 8-bit cells, 32,768 16-bit LE cells, or 40x25
// Live Screen RAM) so crafted recipes cannot trigger multi-gigabyte
// allocations or 16M-cell wraparound reads.
[[nodiscard]] QSize ClampViceMapSizeToRamCapacity(
    const QSize& raw_size,
    bool is_custom_map,
    bool is_16bit_le) noexcept
{
    const int max_width = is_custom_map ? State::kMaxMapDim : 40;
    const int max_height = is_custom_map ? State::kMaxMapDim : 25;
    const int clamped_width = std::clamp(raw_size.width(), 1, max_width);
    const int max_cells = is_custom_map
        ? (is_16bit_le ? (static_cast<int>(vchar64::vice::kViceRamBankBytes) / 2) : static_cast<int>(vchar64::vice::kViceRamBankBytes))
        : (40 * 25);
    const int height_cap = std::max(1, std::min(max_height, max_cells / clamped_width));
    const int clamped_height = std::clamp(raw_size.height(), 1, height_cap);
    return QSize(clamped_width, clamped_height);
}

// Reads one byte from a 64 KiB C64 RAM bank with 16-bit wraparound.
[[nodiscard]] inline uint8_t ReadRamByte(const uint8_t* ram_64k, uint32_t address) noexcept
{
    return ram_64k[address & 0xFFFFU];
}

// Reads one 4-bit color entry from either custom RAM (`colorRamAddress >= 0`)
// or the 1,024-byte hardware `$D800` Color RAM snapshot buffer. Returns
// `State::TILE_COLORS_DEFAULT` when hardware Color RAM is unavailable or out
// of bounds.
[[nodiscard]] inline uint8_t ReadColorRamNibble(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& config,
    size_t index) noexcept
{
    if (config.colorRamAddress >= 0) {
        const uint32_t byte_address = static_cast<uint32_t>(config.colorRamAddress)
            + static_cast<uint32_t>(index);
        return static_cast<uint8_t>(ram_64k[byte_address & 0xFFFFU] & 0x0FU);
    }
    if (color_ram_1024 != nullptr && index < 1024U) {
        return static_cast<uint8_t>(color_ram_1024[index] & 0x0FU);
    }
    return State::TILE_COLORS_DEFAULT;
}

// Returns true when `config` selects Bitmap Multicolor rather than Bitmap
// Hi-Res.
[[nodiscard]] inline bool IsBitmapMulticolorConfig(
    const vchar64::vice::ViceRipConfig& config) noexcept
{
    return (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
        || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
}

// Reads an integer color from `json_object[key]` (defaulting to `fallback`)
// and returns it clamped to valid 4-bit C64 palette bounds (`0..15`).
[[nodiscard]] uint8_t ReadClampedColorNibble(
    const QJsonObject& json_object,
    const QString& key,
    uint8_t fallback)
{
    return static_cast<uint8_t>(std::clamp(json_object.value(key).toInt(static_cast<int>(fallback)), 0, 15));
}

// Clamps a serialized integer to a valid `ViceTilesetMode` enumerator.
[[nodiscard]] vchar64::vice::ViceTilesetMode ViceTilesetModeFromInt(int raw_mode) noexcept
{
    const int clamped_mode = std::clamp(
        raw_mode,
        static_cast<int>(vchar64::vice::ViceTilesetMode::kStandard1x1),
        static_cast<int>(vchar64::vice::ViceTilesetMode::kTileTable));
    return static_cast<vchar64::vice::ViceTilesetMode>(clamped_mode);
}

} // namespace

namespace vchar64::vice {

std::array<uint8_t, 64> ApplyPaletteOverridesToVicRegisters(
    const std::array<uint8_t, 64>& raw_vic_registers,
    const VicePaletteOverrides& overrides) noexcept
{
    std::array<uint8_t, 64> effective = raw_vic_registers;
    if (overrides.vicBgColors.has_value()) {
        for (size_t i = 0U; i < 4U; ++i) {
            effective[0x21U + i] = static_cast<uint8_t>((*overrides.vicBgColors)[i] & 0x0FU);
        }
    }
    return effective;
}

uint8_t EffectiveGlobalForeground(const VicePaletteOverrides& overrides) noexcept
{
    if (overrides.globalForeground.has_value()) {
        return static_cast<uint8_t>(*overrides.globalForeground & 0x0FU);
    }
    return State::TILE_COLORS_DEFAULT;
}

int FormulaicMaxInterleaved(
    QSize tile_size,
    uint8_t character_mode,
    State::TileLayoutMode layout_mode) noexcept
{
    const int tile_width = std::clamp(tile_size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_size.height(), 1, State::MAX_TILE_HEIGHT);
    const int budget = FormulaicCharBudget(character_mode);
    if (layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) {
        return std::clamp(budget, tile_width, State::kMaxInterleaved);
    }
    return std::clamp(budget / (tile_width * tile_height), 1, State::kMaxInterleaved);
}

State::TileProperties BuildFormulaicTileProperties(const ViceRipConfig& config) noexcept
{
    const int tile_width = std::clamp(config.tileSize.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(config.tileSize.height(), 1, State::MAX_TILE_HEIGHT);
    const State::TileLayoutMode layout_mode = (config.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
        ? State::TILE_LAYOUT_FORMULA_SHEET
        : State::TILE_LAYOUT_FORMULA;
    const int min_stride = (layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) ? tile_width : 1;
    const int max_stride = std::max(
        min_stride,
        FormulaicMaxInterleaved(QSize(tile_width, tile_height), config.characterMode, layout_mode));
    const int clamped_stride = std::clamp(config.tileInterleaved, min_stride, max_stride);
    return State::TileProperties {
        QSize(tile_width, tile_height),
        clamped_stride,
        layout_mode,
        0
    };
}

int EffectiveMaxTilesForConfig(const ViceRipConfig& config) noexcept
{
    if (config.pictureRipMode) {
        return kBitmapScreenCells;
    }
    if (config.tilesetMode == ViceTilesetMode::kTileTable) {
        return std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles);
    }
    if (config.tilesetMode == ViceTilesetMode::kFormulaic) {
        // Match RipTilesetTable() and FindMapsMatchingLiveScreen() by honoring
        // ECM's 64-character budget instead of assuming 256 glyphs.
        return State::formulaMaxTiles(
            BuildFormulaicTileProperties(config),
            FormulaicCharBudget(config.characterMode));
    }
    return 256;
}

bool RecipeRequiresUnalignedAddresses(const ViceRipConfig& config) noexcept
{
    const bool unaligned_primary = config.pictureRipMode
        ? (((config.charsetOrBitmapAddress % 0x2000U) != 0U)
              || (config.charsetOrBitmapAddress > kMaxAlignedBitmapAddress))
        : (((config.charsetOrBitmapAddress % 2048U) != 0U)
              || (config.charsetOrBitmapAddress > kMaxAlignedCharsetAddress));
    return unaligned_primary
        || ((config.screenRamAddress % 1024U) != 0U)
        || (config.screenRamAddress > kMaxAlignedScreenAddress);
}

State::CharsetBuffer RipCharsetBytes(
    const uint8_t* ram_64k,
    const ViceRipConfig& config)
{
    const size_t byte_count = config.pictureRipMode
        ? (static_cast<size_t>(kBitmapScreenCells) * 8U)
        : static_cast<size_t>(State::CHAR_BUFFER_SIZE);
    State::CharsetBuffer charset(byte_count, 0U);
    if (ram_64k == nullptr) {
        return charset;
    }

    const uint32_t base_address = static_cast<uint32_t>(config.charsetOrBitmapAddress);
    for (size_t i = 0U; i < byte_count; ++i) {
        charset[i] = ReadRamByte(ram_64k, base_address + static_cast<uint32_t>(i));
    }
    return charset;
}

RippedTilesetData RipTilesetTable(
    const uint8_t* ram_64k,
    const ViceRipConfig& config)
{
    RippedTilesetData result;
    if (config.pictureRipMode) {
        result.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            kBitmapScreenCells
        };
        result.tileTable.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        for (int i = 0; i < kBitmapScreenCells; ++i) {
            result.tileTable[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        return result;
    }

    if (config.tilesetMode == ViceTilesetMode::kStandard1x1) {
        result.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_FORMULA,
            0
        };
        return result;
    }

    if (config.tilesetMode == ViceTilesetMode::kFormulaic) {
        result.tileProperties = BuildFormulaicTileProperties(config);
        return result;
    }

    const int tile_width = std::clamp(config.tileSize.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(config.tileSize.height(), 1, State::MAX_TILE_HEIGHT);
    const int tile_count = std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles);
    const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
    const size_t entry_count = static_cast<size_t>(tile_count) * tile_area;

    result.tileProperties = State::TileProperties {
        QSize(tile_width, tile_height),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        tile_count
    };
    if (config.customTileTableOverride.size() == entry_count) {
        result.tileTable = config.customTileTableOverride;
        return result;
    }
    result.tileTable.assign(entry_count, 0U);
    if (ram_64k == nullptr) {
        return result;
    }

    const uint32_t tile_base = static_cast<uint32_t>(config.tileTableAddress);
    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const uint32_t source_offset = ResolveViceTileTableOffset(
                    tile_index,
                    sub_x,
                    sub_y,
                    tile_width,
                    tile_height,
                    tile_count,
                    config.tileLayout);
                const size_t dest_index = static_cast<size_t>(tile_index) * tile_area
                    + static_cast<size_t>(sub_y) * static_cast<size_t>(tile_width)
                    + static_cast<size_t>(sub_x);
                result.tileTable[dest_index] = ReadRamByte(ram_64k, tile_base + source_offset);
            }
        }
    }
    return result;
}

std::vector<uint8_t> RipCharMaterials(
    const uint8_t* ram_64k,
    const ViceRipConfig& config)
{
    if (ram_64k == nullptr || config.pictureRipMode || config.charMaterialsRamAddress < 0) {
        return { };
    }

    const uint32_t materials_base = static_cast<uint32_t>(config.charMaterialsRamAddress);
    std::vector<uint8_t> materials(static_cast<size_t>(State::kLegacyTileColorsCount), 0U);
    for (size_t i = 0U; i < materials.size(); ++i) {
        const uint8_t raw_byte = ReadRamByte(ram_64k, materials_base + static_cast<uint32_t>(i));
        materials[i] = config.charMaterialsHighNibble
            ? static_cast<uint8_t>((raw_byte >> 4U) & State::kMaxCharMaterial)
            : static_cast<uint8_t>(raw_byte & State::kMaxCharMaterial);
    }
    return materials;
}

RippedMapData RipMapBuffers(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const ViceRipConfig& config)
{
    RippedMapData result;
    if (ram_64k == nullptr) {
        return result;
    }

    if (config.pictureRipMode) {
        const bool is_multicolor = IsBitmapMulticolorConfig(config);
        result.mapSize = QSize(40, 25);
        result.mapCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        result.colorCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        result.screenColorCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);

        for (int i = 0; i < kBitmapScreenCells; ++i) {
            const size_t cell_index = static_cast<size_t>(i);
            const uint8_t screen_byte = ReadRamByte(
                ram_64k,
                static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            const uint8_t color_byte = ReadColorRamNibble(ram_64k, color_ram_1024, config, cell_index);
            result.mapCells[cell_index] = static_cast<uint16_t>(i);
            result.screenColorCells[cell_index] = screen_byte;
            result.colorCells[cell_index] = is_multicolor
                ? color_byte
                : static_cast<uint8_t>((screen_byte >> 4U) & 0x0FU);
        }
        return result;
    }

    const bool is_custom_map = (config.mapRamAddress >= 0);
    const QSize raw_clamped(
        std::clamp(config.mapSize.width(), 1, State::kMaxMapDim),
        std::clamp(config.mapSize.height(), 1, State::kMaxMapDim));
    const size_t raw_cells_count = static_cast<size_t>(raw_clamped.width())
        * static_cast<size_t>(raw_clamped.height());
    const bool has_valid_override = !config.customMapCellsOverride.empty()
        && config.customMapCellsOverride.size() == raw_cells_count;
    const QSize effective_map_size = has_valid_override
        ? raw_clamped
        : ClampViceMapSizeToRamCapacity(config.mapSize, is_custom_map, config.map16BitLE);
    const int map_width = effective_map_size.width();
    const int map_height = effective_map_size.height();
    const size_t map_cells_count = static_cast<size_t>(map_width) * static_cast<size_t>(map_height);

    result.mapSize = QSize(map_width, map_height);
    if (has_valid_override) {
        result.mapCells = config.customMapCellsOverride;
        const int max_valid_cell = EffectiveMaxTilesForConfig(config);
        for (uint16_t& cell : result.mapCells) {
            if (static_cast<int>(cell) >= max_valid_cell) {
                cell = 0U;
            }
        }
        if (config.customMapColorsOverride.size() == map_cells_count) {
            result.colorCells = config.customMapColorsOverride;
            for (uint8_t& color_entry : result.colorCells) {
                color_entry = static_cast<uint8_t>(color_entry & 0x0FU);
            }
        } else {
            result.colorCells.assign(map_cells_count, State::TILE_COLORS_DEFAULT);
            const int tile_width = std::max(1, config.tileSize.width());
            const int tile_height = std::max(1, config.tileSize.height());
            const bool sample_live_screen_stride = !is_custom_map
                && (config.tilesetMode != ViceTilesetMode::kStandard1x1);
            for (int y = 0; y < map_height; ++y) {
                for (int x = 0; x < map_width; ++x) {
                    const size_t dest_index = static_cast<size_t>(y) * static_cast<size_t>(map_width)
                        + static_cast<size_t>(x);
                    size_t color_index = dest_index;
                    if (sample_live_screen_stride) {
                        const size_t screen_x = static_cast<size_t>(x) * static_cast<size_t>(tile_width);
                        const size_t screen_y = static_cast<size_t>(y) * static_cast<size_t>(tile_height);
                        if (screen_x < 40U && screen_y < 25U) {
                            color_index = screen_y * 40U + screen_x;
                        }
                    }
                    result.colorCells[dest_index] = ReadColorRamNibble(ram_64k, color_ram_1024, config, color_index);
                }
            }
        }
        return result;
    }

    result.mapCells.assign(map_cells_count, 0U);
    result.colorCells.assign(map_cells_count, State::TILE_COLORS_DEFAULT);

    // Live Screen RAM (mapRamAddress < 0) is always 1-byte row-major VIC-II
    // video matrix memory, so remembered Custom Map Flip-Y / Column-Major or
    // 16-bit LE settings apply strictly when is_custom_map is true.
    const uint32_t map_base = is_custom_map
        ? static_cast<uint32_t>(config.mapRamAddress)
        : static_cast<uint32_t>(config.screenRamAddress);
    const ViceMapLayout effective_layout = is_custom_map
        ? config.mapLayout
        : ViceMapLayout::kRowMajor;
    const bool effective_16bit_le = is_custom_map && config.map16BitLE;
    const int max_valid_cell = EffectiveMaxTilesForConfig(config);

    // When inspecting Live Screen RAM in Formulaic multi-char mode, sample each
    // tile's top-left (x * W, y * H) screen cell and invert the active formula
    // (Linear, Interleaved, or 2D Sheet) back into a native tile index.
    if (!is_custom_map && config.tilesetMode == ViceTilesetMode::kFormulaic) {
        const State::TileProperties formula_tile_properties = BuildFormulaicTileProperties(config);
        const int tile_width = std::max(1, formula_tile_properties.size.width());
        const int tile_height = std::max(1, formula_tile_properties.size.height());
        const bool is_ecm = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
        const int char_budget = FormulaicCharBudget(config.characterMode);
        for (int y = 0; y < map_height; ++y) {
            for (int x = 0; x < map_width; ++x) {
                const size_t dest_index = static_cast<size_t>(y) * static_cast<size_t>(map_width)
                    + static_cast<size_t>(x);
                const size_t screen_x = static_cast<size_t>(x) * static_cast<size_t>(tile_width);
                const size_t screen_y = static_cast<size_t>(y) * static_cast<size_t>(tile_height);
                if (screen_x >= 40U || screen_y >= 25U) {
                    result.mapCells[dest_index] = uint16_t { 0U };
                    result.colorCells[dest_index] = State::TILE_COLORS_DEFAULT;
                    continue;
                }
                const size_t screen_index = screen_y * 40U + screen_x;
                uint8_t top_left_char = ReadRamByte(ram_64k, map_base + static_cast<uint32_t>(screen_index));
                if (is_ecm) {
                    top_left_char = static_cast<uint8_t>(top_left_char & 0x3FU);
                }
                const int tile_id = State::formulaTileFromCharIndex(
                    formula_tile_properties,
                    static_cast<int>(top_left_char),
                    char_budget);
                result.mapCells[dest_index] = (tile_id >= 0 && tile_id < max_valid_cell)
                    ? static_cast<uint16_t>(tile_id)
                    : uint16_t { 0U };
                result.colorCells[dest_index] = ReadColorRamNibble(ram_64k, color_ram_1024, config, screen_index);
            }
        }
        return result;
    }

    for (int y = 0; y < map_height; ++y) {
        for (int x = 0; x < map_width; ++x) {
            const size_t dest_index = static_cast<size_t>(y) * static_cast<size_t>(map_width)
                + static_cast<size_t>(x);
            const size_t source_index = MapSourceCellIndex(x, y, map_width, map_height, effective_layout);

            uint16_t raw_cell = 0U;
            if (effective_16bit_le) {
                const uint32_t byte_address = map_base + static_cast<uint32_t>(source_index) * 2U;
                const uint16_t low_byte = ReadRamByte(ram_64k, byte_address);
                const uint16_t high_byte = ReadRamByte(ram_64k, byte_address + 1U);
                raw_cell = static_cast<uint16_t>(low_byte | static_cast<uint16_t>(high_byte << 8U));
            } else {
                raw_cell = static_cast<uint16_t>(ReadRamByte(ram_64k, map_base + static_cast<uint32_t>(source_index)));
            }

            result.mapCells[dest_index] = (static_cast<int>(raw_cell) < max_valid_cell)
                ? raw_cell
                : uint16_t { 0U };
            result.colorCells[dest_index] = ReadColorRamNibble(ram_64k, color_ram_1024, config, source_index);
        }
    }
    return result;
}

RippedPaletteData RipPaletteAndColorTables(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config,
    const State::MapBuffer& map_cells,
    const State::ColorMapBuffer& color_cells)
{
    RippedPaletteData result;
    if (vic_registers_64 != nullptr) {
        result.vicBgColors[0] = static_cast<uint8_t>(vic_registers_64[0x21] & 0x0FU);
        result.vicBgColors[1] = static_cast<uint8_t>(vic_registers_64[0x22] & 0x0FU);
        result.vicBgColors[2] = static_cast<uint8_t>(vic_registers_64[0x23] & 0x0FU);
        result.vicBgColors[3] = static_cast<uint8_t>(vic_registers_64[0x24] & 0x0FU);
    }

    if (config.pictureRipMode) {
        result.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        result.tileColors.assign(static_cast<size_t>(kBitmapScreenCells), State::TILE_COLORS_DEFAULT);
        result.tileScreenColors.assign(static_cast<size_t>(kBitmapScreenCells), State::kDefaultScreenColor);
        if (ram_64k == nullptr) {
            return result;
        }
        const bool is_multicolor = IsBitmapMulticolorConfig(config);
        for (int i = 0; i < kBitmapScreenCells; ++i) {
            const size_t cell_index = static_cast<size_t>(i);
            const uint8_t screen_byte = ReadRamByte(
                ram_64k,
                static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            const uint8_t color_byte = ReadColorRamNibble(ram_64k, color_ram_1024, config, cell_index);
            result.tileScreenColors[cell_index] = screen_byte;
            result.tileColors[cell_index] = is_multicolor
                ? color_byte
                : static_cast<uint8_t>((screen_byte >> 4U) & 0x0FU);
        }
        return result;
    }

    if (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF)) {
        result.foregroundColorMode = static_cast<State::ForegroundColorMode>(config.foregroundColorMode);
    } else {
        result.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    }

    const size_t tile_color_count = (config.tilesetMode == ViceTilesetMode::kTileTable)
        ? static_cast<size_t>(std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles))
        : static_cast<size_t>(State::kLegacyTileColorsCount);
    result.tileColors.assign(tile_color_count, State::TILE_COLORS_DEFAULT);

    if (config.tileOrCharColorRamAddress >= 0 && ram_64k != nullptr) {
        const uint32_t color_base = static_cast<uint32_t>(config.tileOrCharColorRamAddress);
        for (size_t i = 0U; i < result.tileColors.size(); ++i) {
            result.tileColors[i] = static_cast<uint8_t>(
                ReadRamByte(ram_64k, color_base + static_cast<uint32_t>(i)) & 0x0FU);
        }

        std::array<uint8_t, State::kLegacyTileColorsCount> char_colors { };
        for (size_t i = 0U; i < char_colors.size(); ++i) {
            char_colors[i] = static_cast<uint8_t>(
                ReadRamByte(ram_64k, color_base + static_cast<uint32_t>(i)) & 0x0FU);
        }
        result.charColors = char_colors;
    } else {
        // Reverse-scan Color RAM so the top-left occurrence of each character/tile
        // sets its guessed per-tile color (matching One Per Tile preview semantics).
        const size_t cell_count = std::min(map_cells.size(), color_cells.size());
        for (size_t i = cell_count; i > 0U; --i) {
            const size_t cell_index = i - 1U;
            const size_t tile_index = static_cast<size_t>(map_cells[cell_index]);
            if (tile_index < result.tileColors.size()) {
                result.tileColors[tile_index] = static_cast<uint8_t>(color_cells[cell_index] & 0x0FU);
            }
        }
    }
    return result;
}

Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const uint8_t* buffer_64k,
    const uint8_t* color_ram_1024,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config)
{
    if (buffer_64k == nullptr || color_ram_1024 == nullptr || vic_registers_64 == nullptr) {
        return Result<ImportReport>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Null snapshot buffer passed to RipFromViceSnapshot"));
    }

    const State::CharsetBuffer charset = RipCharsetBytes(buffer_64k, config);
    RippedTilesetData tileset = RipTilesetTable(buffer_64k, config);
    RippedMapData map_data = RipMapBuffers(buffer_64k, color_ram_1024, config);
    RippedPaletteData palette_data = RipPaletteAndColorTables(
        buffer_64k,
        color_ram_1024,
        vic_registers_64,
        config,
        map_data.mapCells,
        map_data.colorCells);

    if (config.pictureRipMode) {
        const bool is_multicolor = IsBitmapMulticolorConfig(config);
        const State::CharacterMode target_mode = is_multicolor
            ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
            : State::CHARACTER_MODE_BITMAP_HIRES;
        if (!state.assignImportedBuffers(
                charset,
                palette_data.tileColors,
                map_data.mapSize,
                std::vector<State::MapBuffer> { std::move(map_data.mapCells) },
                std::vector<State::ColorMapBuffer> { std::move(map_data.colorCells) },
                tileset.tileProperties,
                std::move(tileset.tileTable),
                target_mode,
                std::move(palette_data.tileScreenColors),
                std::vector<State::ScreenColorMapBuffer> { std::move(map_data.screenColorCells) })) {
            return Result<ImportReport>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to commit VICE Picture Rip bitmap into State"));
        }

        state.setPenColorDirect(State::PEN_BACKGROUND, palette_data.vicBgColors[0]);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, palette_data.vicBgColors[1]);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, palette_data.vicBgColors[2]);
        state.setPenColorDirect(State::PEN_BACKGROUND3, palette_data.vicBgColors[3]);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
        state.setEntityDataDirect({ }, { });

        ImportReport report;
        report.bytesRead = 8000 + 1000 + (is_multicolor ? 1000 : 0);
        return Result<ImportReport>::ok(std::move(report));
    }

    State::CharacterMode target_mode = State::CHARACTER_MODE_HIRES;
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR)) {
        target_mode = State::CHARACTER_MODE_MULTICOLOR;
    } else if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR)) {
        target_mode = State::CHARACTER_MODE_EXTENDED_COLOR;
    }

    const size_t map_cells_count = map_data.mapCells.size();
    if (!state.assignImportedBuffers(
            charset,
            palette_data.tileColors,
            map_data.mapSize,
            std::vector<State::MapBuffer> { std::move(map_data.mapCells) },
            std::vector<State::ColorMapBuffer> { std::move(map_data.colorCells) },
            tileset.tileProperties,
            std::move(tileset.tileTable),
            target_mode)) {
        return Result<ImportReport>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit VICE snapshot rip into State"));
    }

    if (palette_data.charColors.has_value()) {
        state.setCharColorsDirect(palette_data.charColors->data(), palette_data.charColors->size());
    }

    const std::vector<uint8_t> materials = RipCharMaterials(buffer_64k, config);
    if (!materials.empty()) {
        state.setCharMaterialsDirect(materials.data(), materials.size());
    } else {
        state.setCharMaterialsDirect(nullptr, 0U);
    }

    state.setPenColorDirect(State::PEN_BACKGROUND, palette_data.vicBgColors[0]);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, palette_data.vicBgColors[1]);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, palette_data.vicBgColors[2]);
    state.setPenColorDirect(State::PEN_BACKGROUND3, palette_data.vicBgColors[3]);
    state.setForegroundColorModeDirect(palette_data.foregroundColorMode);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
    state.setEntityDataDirect({ }, { });

    ImportReport report;
    report.bytesRead = static_cast<qint64>(charset.size() + map_cells_count);
    return Result<ImportReport>::ok(std::move(report));
}

Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const ViceSnapshot& snapshot,
    const ViceRipConfig& config,
    const VicePaletteOverrides& overrides)
{
    const std::array<uint8_t, 64> effective_vic = ApplyPaletteOverridesToVicRegisters(
        snapshot.rawVicRegisters(),
        overrides);
    Result<ImportReport> result = RipFromViceSnapshot(
        state,
        snapshot.ramBankData(config.ramBank),
        snapshot.colorRam().data(),
        effective_vic.data(),
        config);
    if (result.isOk()) {
        // Unconditionally reset PEN_FOREGROUND because State::assignImportedBuffers()
        // preserves existing _penColors; clearing overrides.globalForeground on a
        // reused preview State must revert to State::TILE_COLORS_DEFAULT.
        state.setPenColorDirect(State::PEN_FOREGROUND, EffectiveGlobalForeground(overrides));
    }
    return result;
}

QJsonObject SerializeViceRipRecipe(const ViceRipRecipe& recipe)
{
    const ViceRipConfig& config = recipe.config;
    const bool is_bitmap = config.pictureRipMode;
    const int serialized_char_mode = is_bitmap
        ? (IsBitmapMulticolorConfig(config) ? 1 : 0)
        : std::clamp(static_cast<int>(config.characterMode), 0, 2);

    // Translate State::ForegroundColorMode (GLOBAL=0, PER_CHAR=2) into the
    // legacy v1 UI combo index (0=PER_CHAR, 2=GLOBAL) so v1 and v2 presets stay compatible.
    const State::ForegroundColorMode foreground_mode = (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF))
        ? static_cast<State::ForegroundColorMode>(config.foregroundColorMode)
        : State::FOREGROUND_COLOR_PER_CHAR;
    const int legacy_foreground_mode = LegacyComboIndexForForegroundMode(foreground_mode);

    const ViceTilesetMode effective_tileset_mode = is_bitmap
        ? ViceTilesetMode::kStandard1x1
        : config.tilesetMode;
    const bool use_tile_table = (effective_tileset_mode == ViceTilesetMode::kTileTable);
    const State::TileLayoutMode serialized_formulaic_layout = (config.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
        ? State::TILE_LAYOUT_FORMULA_SHEET
        : State::TILE_LAYOUT_FORMULA;
    const int serialized_interleaved = std::clamp(config.tileInterleaved, 1, State::kMaxInterleaved);
    const bool map_source_custom = !is_bitmap && (config.mapRamAddress >= 0);

    QJsonObject json_object;
    json_object.insert(QStringLiteral("schemaVersion"), ViceRipRecipe::kCurrentSchemaVersion);

    // Legacy 16 keys (preserved verbatim for v1 Preferences compatibility).
    json_object.insert(QStringLiteral("charsetAddr"), static_cast<int>(config.charsetOrBitmapAddress));
    json_object.insert(QStringLiteral("screenAddr"), static_cast<int>(config.screenRamAddress));
    json_object.insert(QStringLiteral("charMode"), serialized_char_mode);
    json_object.insert(QStringLiteral("fgMode"), legacy_foreground_mode);
    json_object.insert(QStringLiteral("pictureRip"), is_bitmap);
    json_object.insert(
        QStringLiteral("colorAddr"),
        (config.colorRamAddress >= 0) ? std::clamp(config.colorRamAddress, 0, 0xFFFF) : -1);
    json_object.insert(QStringLiteral("useTileTable"), use_tile_table);
    if (effective_tileset_mode == ViceTilesetMode::kFormulaic) {
        json_object.insert(QStringLiteral("tilesetMode"), static_cast<int>(effective_tileset_mode));
        json_object.insert(QStringLiteral("formulaicLayout"), static_cast<int>(serialized_formulaic_layout));
        json_object.insert(QStringLiteral("tileInterleaved"), serialized_interleaved);
    }
    json_object.insert(QStringLiteral("tileTableAddr"), static_cast<int>(config.tileTableAddress));
    json_object.insert(QStringLiteral("tileW"), std::clamp(config.tileSize.width(), 1, State::MAX_TILE_WIDTH));
    json_object.insert(QStringLiteral("tileH"), std::clamp(config.tileSize.height(), 1, State::MAX_TILE_HEIGHT));
    json_object.insert(QStringLiteral("tileCount"), std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles));

    // Extended tile/material/map keys.
    json_object.insert(QStringLiteral("tileLayout"), static_cast<int>(config.tileLayout));
    json_object.insert(
        QStringLiteral("tileColorAddr"),
        (config.tileOrCharColorRamAddress >= 0) ? std::clamp(config.tileOrCharColorRamAddress, 0, 0xFFFF) : -1);
    json_object.insert(
        QStringLiteral("materialsAddr"),
        (config.charMaterialsRamAddress >= 0) ? std::clamp(config.charMaterialsRamAddress, 0, 0xFFFF) : -1);
    json_object.insert(QStringLiteral("materialsHighNibble"), config.charMaterialsHighNibble);
    json_object.insert(QStringLiteral("mapSourceCustom"), map_source_custom);
    json_object.insert(
        QStringLiteral("mapAddr"),
        map_source_custom ? std::clamp(config.mapRamAddress, 0, 0xFFFF) : 0xE000);
    json_object.insert(QStringLiteral("mapWidth"), std::clamp(config.mapSize.width(), 1, State::kMaxMapDim));
    json_object.insert(QStringLiteral("mapHeight"), std::clamp(config.mapSize.height(), 1, State::kMaxMapDim));
    json_object.insert(QStringLiteral("mapLayout"), static_cast<int>(config.mapLayout));
    json_object.insert(QStringLiteral("map16BitLE"), config.map16BitLE);

    // Schema v2 fields.
    json_object.insert(QStringLiteral("ramBank"), std::clamp(config.ramBank, 0, kMaxC128RamBanks - 1));

    if (config.mapCropRect.has_value()) {
        const QRect normalized_crop = config.mapCropRect->normalized();
        if (normalized_crop.width() > 0 && normalized_crop.height() > 0) {
            QJsonObject crop_json;
            crop_json.insert(QStringLiteral("x"), normalized_crop.x());
            crop_json.insert(QStringLiteral("y"), normalized_crop.y());
            crop_json.insert(QStringLiteral("w"), normalized_crop.width());
            crop_json.insert(QStringLiteral("h"), normalized_crop.height());
            json_object.insert(QStringLiteral("mapCropRect"), crop_json);
        }
    }

    const VicePaletteOverrides& palette_overrides = recipe.paletteOverrides;
    if (palette_overrides.vicBgColors.has_value() || palette_overrides.globalForeground.has_value()) {
        QJsonObject palette_json;
        if (palette_overrides.vicBgColors.has_value()) {
            palette_json.insert(QStringLiteral("d021"), static_cast<int>((*palette_overrides.vicBgColors)[0] & 0x0FU));
            palette_json.insert(QStringLiteral("d022"), static_cast<int>((*palette_overrides.vicBgColors)[1] & 0x0FU));
            palette_json.insert(QStringLiteral("d023"), static_cast<int>((*palette_overrides.vicBgColors)[2] & 0x0FU));
            palette_json.insert(QStringLiteral("d024"), static_cast<int>((*palette_overrides.vicBgColors)[3] & 0x0FU));
        }
        if (palette_overrides.globalForeground.has_value()) {
            palette_json.insert(QStringLiteral("globalFg"), static_cast<int>(*palette_overrides.globalForeground & 0x0FU));
        }
        json_object.insert(QStringLiteral("paletteOverrides"), palette_json);
    }

    return json_object;
}

QByteArray SerializeViceRipRecipeJson(const ViceRipRecipe& recipe, bool compact)
{
    const QJsonDocument document(SerializeViceRipRecipe(recipe));
    return document.toJson(compact ? QJsonDocument::Compact : QJsonDocument::Indented);
}

Result<ViceRipRecipe> DeserializeViceRipRecipe(const QJsonObject& json_object)
{
    // Unversioned legacy Preferences presets omit schemaVersion and parse as v1.
    int schema_version = 1;
    if (json_object.contains(QStringLiteral("schemaVersion"))) {
        const QJsonValue version_value = json_object.value(QStringLiteral("schemaVersion"));
        if (!version_value.isDouble()) {
            return Result<ViceRipRecipe>::err(
                ErrorCode::UnsupportedVersion,
                QStringLiteral("Invalid non-numeric schemaVersion in VICE rip recipe"));
        }
        schema_version = version_value.toInt(-1);
        if (schema_version < 1 || schema_version > ViceRipRecipe::kCurrentSchemaVersion) {
            return Result<ViceRipRecipe>::err(
                ErrorCode::UnsupportedVersion,
                QStringLiteral("Unsupported VICE rip recipe schemaVersion (%1)").arg(schema_version));
        }
    }

    ViceRipRecipe recipe;
    ViceRipConfig& config = recipe.config;

    config.ramBank = std::clamp(json_object.value(QStringLiteral("ramBank")).toInt(0), 0, kMaxC128RamBanks - 1);
    config.charsetOrBitmapAddress = static_cast<uint16_t>(
        std::clamp(json_object.value(QStringLiteral("charsetAddr")).toInt(0x2000), 0, 0xFFFF));
    config.screenRamAddress = static_cast<uint16_t>(
        std::clamp(json_object.value(QStringLiteral("screenAddr")).toInt(0x0400), 0, 0xFFFF));

    const bool picture_rip = json_object.value(QStringLiteral("pictureRip")).toBool(false);
    config.pictureRipMode = picture_rip;

    const int raw_char_mode = json_object.value(QStringLiteral("charMode")).toInt(0);
    if (picture_rip) {
        const bool is_multicolor = (raw_char_mode == 1)
            || (raw_char_mode == static_cast<int>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        config.characterMode = static_cast<uint8_t>(
            is_multicolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
    } else {
        config.characterMode = static_cast<uint8_t>(std::clamp(raw_char_mode, 0, 2));
    }

    // Legacy v1 JSON stores UI combo indices (0=PER_CHAR, 1=PER_TILE, 2=GLOBAL,
    // 3=PER_CHAR_DEF); swap 0 <-> 2 back into State::ForegroundColorMode values.
    const int raw_foreground_mode = std::clamp(json_object.value(QStringLiteral("fgMode")).toInt(0), 0, 3);
    config.foregroundColorMode = static_cast<uint8_t>(ForegroundModeForLegacyComboIndex(raw_foreground_mode));

    const int raw_color_address = json_object.value(QStringLiteral("colorAddr")).toInt(-1);
    config.colorRamAddress = (raw_color_address >= 0) ? std::clamp(raw_color_address, 0, 0xFFFF) : -1;

    if (picture_rip) {
        config.tilesetMode = ViceTilesetMode::kStandard1x1;
    } else if (json_object.contains(QStringLiteral("tilesetMode"))) {
        config.tilesetMode = ViceTilesetModeFromInt(
            json_object.value(QStringLiteral("tilesetMode")).toInt(static_cast<int>(ViceTilesetMode::kStandard1x1)));
    } else {
        config.tilesetMode = json_object.value(QStringLiteral("useTileTable")).toBool(false)
            ? ViceTilesetMode::kTileTable
            : ViceTilesetMode::kStandard1x1;
    }
    const int raw_formulaic_layout = json_object.value(QStringLiteral("formulaicLayout")).toInt(0);
    config.formulaicLayoutMode = (raw_formulaic_layout == static_cast<int>(State::TILE_LAYOUT_FORMULA_SHEET))
        ? State::TILE_LAYOUT_FORMULA_SHEET
        : State::TILE_LAYOUT_FORMULA;
    config.tileInterleaved = std::clamp(
        json_object.value(QStringLiteral("tileInterleaved")).toInt((config.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET) ? 16 : 1),
        1,
        State::kMaxInterleaved);
    config.tileTableAddress = static_cast<uint16_t>(
        std::clamp(json_object.value(QStringLiteral("tileTableAddr")).toInt(0), 0, 0xFFFF));
    const int default_tile_dimension = (config.tilesetMode != ViceTilesetMode::kStandard1x1) ? 2 : 1;
    const int tile_width = std::clamp(
        json_object.value(QStringLiteral("tileW")).toInt(default_tile_dimension),
        1,
        State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(
        json_object.value(QStringLiteral("tileH")).toInt(default_tile_dimension),
        1,
        State::MAX_TILE_HEIGHT);
    config.tileSize = QSize(tile_width, tile_height);
    config.tileCount = std::clamp(json_object.value(QStringLiteral("tileCount")).toInt(64), 1, State::kMaxArbitraryTiles);
    config.tileLayout = static_cast<ViceTileLayout>(
        std::clamp(json_object.value(QStringLiteral("tileLayout")).toInt(0), 0, 3));

    const int raw_tile_color_address = json_object.value(QStringLiteral("tileColorAddr")).toInt(-1);
    config.tileOrCharColorRamAddress = (raw_tile_color_address >= 0)
        ? std::clamp(raw_tile_color_address, 0, 0xFFFF)
        : -1;
    const int raw_materials_address = json_object.value(QStringLiteral("materialsAddr")).toInt(-1);
    config.charMaterialsRamAddress = (raw_materials_address >= 0)
        ? std::clamp(raw_materials_address, 0, 0xFFFF)
        : -1;
    config.charMaterialsHighNibble = json_object.value(QStringLiteral("materialsHighNibble")).toBool(false);

    const bool map_source_custom = !picture_rip && json_object.value(QStringLiteral("mapSourceCustom")).toBool(false);
    config.mapLayout = static_cast<ViceMapLayout>(
        std::clamp(json_object.value(QStringLiteral("mapLayout")).toInt(0), 0, 2));
    config.map16BitLE = json_object.value(QStringLiteral("map16BitLE")).toBool(false);
    if (picture_rip) {
        config.mapRamAddress = -1;
        config.mapSize = QSize(40, 25);
    } else if (map_source_custom) {
        config.mapRamAddress = std::clamp(json_object.value(QStringLiteral("mapAddr")).toInt(0xE000), 0, 0xFFFF);
        config.mapSize = ClampViceMapSizeToRamCapacity(
            QSize(
                json_object.value(QStringLiteral("mapWidth")).toInt(16),
                json_object.value(QStringLiteral("mapHeight")).toInt(25)),
            true,
            config.map16BitLE);
    } else {
        config.mapRamAddress = -1;
        if (json_object.contains(QStringLiteral("mapWidth")) && json_object.contains(QStringLiteral("mapHeight"))) {
            config.mapSize = ClampViceMapSizeToRamCapacity(
                QSize(
                    json_object.value(QStringLiteral("mapWidth")).toInt(40),
                    json_object.value(QStringLiteral("mapHeight")).toInt(25)),
                false,
                false);
        } else if (config.tilesetMode != ViceTilesetMode::kStandard1x1) {
            config.mapSize = QSize(std::max(1, 40 / tile_width), std::max(1, 25 / tile_height));
        } else {
            config.mapSize = QSize(40, 25);
        }
    }

    if (json_object.value(QStringLiteral("mapCropRect")).isObject()) {
        const QJsonObject crop_json = json_object.value(QStringLiteral("mapCropRect")).toObject();
        const int crop_x = crop_json.value(QStringLiteral("x")).toInt(0);
        const int crop_y = crop_json.value(QStringLiteral("y")).toInt(0);
        const int crop_width = crop_json.value(QStringLiteral("w")).toInt(0);
        const int crop_height = crop_json.value(QStringLiteral("h")).toInt(0);
        if (crop_width > 0 && crop_height > 0) {
            config.mapCropRect = QRect(
                std::clamp(crop_x, 0, State::kMaxMapDim - 1),
                std::clamp(crop_y, 0, State::kMaxMapDim - 1),
                std::clamp(crop_width, 1, State::kMaxMapDim),
                std::clamp(crop_height, 1, State::kMaxMapDim));
        }
    }

    if (json_object.value(QStringLiteral("paletteOverrides")).isObject()) {
        const QJsonObject palette_json = json_object.value(QStringLiteral("paletteOverrides")).toObject();
        if (palette_json.contains(QStringLiteral("d021"))
            || palette_json.contains(QStringLiteral("d022"))
            || palette_json.contains(QStringLiteral("d023"))
            || palette_json.contains(QStringLiteral("d024"))) {
            recipe.paletteOverrides.vicBgColors = std::array<uint8_t, 4> {
                ReadClampedColorNibble(palette_json, QStringLiteral("d021"), 0U),
                ReadClampedColorNibble(palette_json, QStringLiteral("d022"), 0U),
                ReadClampedColorNibble(palette_json, QStringLiteral("d023"), 0U),
                ReadClampedColorNibble(palette_json, QStringLiteral("d024"), 0U),
            };
        }
        if (palette_json.contains(QStringLiteral("globalFg"))) {
            recipe.paletteOverrides.globalForeground = ReadClampedColorNibble(
                palette_json,
                QStringLiteral("globalFg"),
                State::TILE_COLORS_DEFAULT);
        }
    }

    return Result<ViceRipRecipe>::ok(std::move(recipe));
}

Result<ViceRipRecipe> DeserializeViceRipRecipeJson(const QByteArray& json_bytes)
{
    QJsonParseError parse_error { };
    const QJsonDocument document = QJsonDocument::fromJson(json_bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError) {
        return Result<ViceRipRecipe>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("Malformed VICE rip recipe JSON: %1").arg(parse_error.errorString()));
    }
    if (!document.isObject()) {
        return Result<ViceRipRecipe>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("VICE rip recipe JSON root must be an object"));
    }
    return DeserializeViceRipRecipe(document.object());
}

} // namespace vchar64::vice
