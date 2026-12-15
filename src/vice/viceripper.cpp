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

// Modular headless VICE snapshot asset rippers and versioned v1/v2 recipe JSON
// serialization codec for vchar64_vice.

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

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/vicesnapshot.h"

namespace {

constexpr int kBitmapScreenCells = 1000;
constexpr uint16_t kMaxAlignedCharsetAddr = 0xF800U;
constexpr uint16_t kMaxAlignedScreenAddr = 0xFC00U;

// Reads one byte from a 64 KiB C64 RAM bank with 16-bit wraparound.
[[nodiscard]] inline uint8_t ReadRamByte(const uint8_t* ram_64k, uint32_t address) noexcept
{
    return ram_64k[address & 0xFFFFU];
}

// Reads one 4-bit color entry from either custom RAM (`colorRamAddress >= 0`)
// or the 1,024-byte hardware `$D800` Color RAM snapshot buffer.
[[nodiscard]] inline uint8_t ReadColorRamNibble(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& config,
    size_t index) noexcept
{
    if (config.colorRamAddress >= 0) {
        const uint32_t addr = static_cast<uint32_t>(config.colorRamAddress)
            + static_cast<uint32_t>(index);
        return static_cast<uint8_t>(ram_64k[addr & 0xFFFFU] & 0x0FU);
    }
    if (color_ram_1024 != nullptr && index < 1024U) {
        return static_cast<uint8_t>(color_ram_1024[index] & 0x0FU);
    }
    return State::TILE_COLORS_DEFAULT;
}

// Resolves whether `config` selects Bitmap Multicolor rather than Bitmap Hi-Res.
[[nodiscard]] inline bool IsBitmapMulticolorConfig(
    const vchar64::vice::ViceRipConfig& config) noexcept
{
    return (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
        || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
}

// Clamps a JSON integer color value to valid 4-bit C64 palette bounds (`0..15`).
[[nodiscard]] uint8_t ReadClampedColorNibble(
    const QJsonObject& obj,
    const QString& key,
    uint8_t fallback)
{
    return static_cast<uint8_t>(std::clamp(obj.value(key).toInt(static_cast<int>(fallback)), 0, 15));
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
    if (overrides.spriteMulticolors.has_value()) {
        effective[0x25U] = static_cast<uint8_t>((*overrides.spriteMulticolors)[0] & 0x0FU);
        effective[0x26U] = static_cast<uint8_t>((*overrides.spriteMulticolors)[1] & 0x0FU);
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

bool RecipeRequiresUnalignedAddresses(const ViceRipConfig& config) noexcept
{
    return ((config.charsetOrBitmapAddress % 2048U) != 0U)
        || (config.charsetOrBitmapAddress > kMaxAlignedCharsetAddr)
        || ((config.screenRamAddress % 1024U) != 0U)
        || (config.screenRamAddress > kMaxAlignedScreenAddr);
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

    const uint32_t base_addr = static_cast<uint32_t>(config.charsetOrBitmapAddress);
    for (size_t i = 0U; i < byte_count; ++i) {
        charset[i] = ReadRamByte(ram_64k, base_addr + static_cast<uint32_t>(i));
    }
    return charset;
}

RippedTilesetData RipTilesetTable(
    const uint8_t* ram_64k,
    const ViceRipConfig& config)
{
    RippedTilesetData out;
    if (config.pictureRipMode) {
        out.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            kBitmapScreenCells
        };
        out.tileTable.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        for (int i = 0; i < kBitmapScreenCells; ++i) {
            out.tileTable[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        return out;
    }

    if (!config.useTileTable) {
        out.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_FORMULA,
            0
        };
        return out;
    }

    const int tile_w = std::clamp(config.tileSize.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_h = std::clamp(config.tileSize.height(), 1, State::MAX_TILE_HEIGHT);
    const int num_tiles = std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles);
    const size_t tile_area = static_cast<size_t>(tile_w) * static_cast<size_t>(tile_h);
    const size_t entries = static_cast<size_t>(num_tiles) * tile_area;

    out.tileProperties = State::TileProperties {
        QSize(tile_w, tile_h),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        num_tiles
    };
    out.tileTable.assign(entries, 0U);
    if (ram_64k == nullptr) {
        return out;
    }

    const uint32_t tile_base = static_cast<uint32_t>(config.tileTableAddress);
    for (int t = 0; t < num_tiles; ++t) {
        for (int ty = 0; ty < tile_h; ++ty) {
            for (int tx = 0; tx < tile_w; ++tx) {
                uint32_t src_offset = 0U;
                switch (config.tileLayout) {
                case ViceTileLayout::kInterleavedRowMajorFlipY:
                    src_offset = static_cast<uint32_t>(t) * static_cast<uint32_t>(tile_area)
                        + static_cast<uint32_t>(tile_h - 1 - ty) * static_cast<uint32_t>(tile_w)
                        + static_cast<uint32_t>(tx);
                    break;
                case ViceTileLayout::kInterleavedColMajor:
                    src_offset = static_cast<uint32_t>(t) * static_cast<uint32_t>(tile_area)
                        + static_cast<uint32_t>(tx) * static_cast<uint32_t>(tile_h)
                        + static_cast<uint32_t>(ty);
                    break;
                case ViceTileLayout::kPlanarRowMajor:
                    src_offset = (static_cast<uint32_t>(ty) * static_cast<uint32_t>(tile_w)
                                     + static_cast<uint32_t>(tx))
                            * static_cast<uint32_t>(num_tiles)
                        + static_cast<uint32_t>(t);
                    break;
                case ViceTileLayout::kInterleavedRowMajor:
                default:
                    src_offset = static_cast<uint32_t>(t) * static_cast<uint32_t>(tile_area)
                        + static_cast<uint32_t>(ty) * static_cast<uint32_t>(tile_w)
                        + static_cast<uint32_t>(tx);
                    break;
                }
                const size_t dst_index = static_cast<size_t>(t) * tile_area
                    + static_cast<size_t>(ty) * static_cast<size_t>(tile_w)
                    + static_cast<size_t>(tx);
                out.tileTable[dst_index] = ReadRamByte(ram_64k, tile_base + src_offset);
            }
        }
    }
    return out;
}

std::vector<uint8_t> RipCharMaterials(
    const uint8_t* ram_64k,
    const ViceRipConfig& config)
{
    if (ram_64k == nullptr || config.pictureRipMode || config.charMaterialsRamAddress < 0) {
        return { };
    }

    const uint32_t mat_base = static_cast<uint32_t>(config.charMaterialsRamAddress);
    std::vector<uint8_t> materials(static_cast<size_t>(State::kLegacyTileColorsCount), 0U);
    for (size_t i = 0U; i < materials.size(); ++i) {
        const uint8_t raw_byte = ReadRamByte(ram_64k, mat_base + static_cast<uint32_t>(i));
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
    RippedMapData out;
    if (ram_64k == nullptr) {
        return out;
    }

    if (config.pictureRipMode) {
        const bool is_mc = IsBitmapMulticolorConfig(config);
        out.mapSize = QSize(40, 25);
        out.mapCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        out.colorCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);
        out.screenColorCells.resize(static_cast<size_t>(kBitmapScreenCells), 0U);

        for (int i = 0; i < kBitmapScreenCells; ++i) {
            const size_t cell_index = static_cast<size_t>(i);
            const uint8_t screen_byte = ReadRamByte(
                ram_64k,
                static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            const uint8_t color_byte = ReadColorRamNibble(ram_64k, color_ram_1024, config, cell_index);
            out.mapCells[cell_index] = static_cast<uint16_t>(i);
            out.screenColorCells[cell_index] = screen_byte;
            out.colorCells[cell_index] = is_mc
                ? color_byte
                : static_cast<uint8_t>((screen_byte >> 4U) & 0x0FU);
        }
        return out;
    }

    const int map_w = std::clamp(config.mapSize.width(), 1, State::kMaxMapDim);
    const int map_h = std::clamp(config.mapSize.height(), 1, State::kMaxMapDim);
    const size_t map_cells_count = static_cast<size_t>(map_w) * static_cast<size_t>(map_h);

    out.mapSize = QSize(map_w, map_h);
    out.mapCells.assign(map_cells_count, 0U);
    out.colorCells.assign(map_cells_count, State::TILE_COLORS_DEFAULT);

    // Live Screen RAM (mapRamAddress < 0) is always 1-byte row-major VIC-II
    // video matrix memory, so remembered Custom Map Flip-Y / Column-Major or
    // 16-bit LE settings apply strictly when is_custom_map is true.
    const bool is_custom_map = (config.mapRamAddress >= 0);
    const uint32_t map_base = is_custom_map
        ? static_cast<uint32_t>(config.mapRamAddress)
        : static_cast<uint32_t>(config.screenRamAddress);
    const ViceMapLayout effective_layout = is_custom_map
        ? config.mapLayout
        : ViceMapLayout::kRowMajor;
    const bool effective_16bit_le = is_custom_map && config.map16BitLE;
    const int max_valid_cell = config.useTileTable
        ? std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles)
        : 256;

    for (int y = 0; y < map_h; ++y) {
        for (int x = 0; x < map_w; ++x) {
            const size_t dst_idx = static_cast<size_t>(y) * static_cast<size_t>(map_w)
                + static_cast<size_t>(x);
            const size_t src_idx = MapSourceCellIndex(x, y, map_w, map_h, effective_layout);

            uint16_t raw_cell = 0U;
            if (effective_16bit_le) {
                const uint32_t byte_addr = map_base + static_cast<uint32_t>(src_idx) * 2U;
                const uint16_t lo = ReadRamByte(ram_64k, byte_addr);
                const uint16_t hi = ReadRamByte(ram_64k, byte_addr + 1U);
                raw_cell = static_cast<uint16_t>(lo | static_cast<uint16_t>(hi << 8U));
            } else {
                raw_cell = static_cast<uint16_t>(ReadRamByte(ram_64k, map_base + static_cast<uint32_t>(src_idx)));
            }

            out.mapCells[dst_idx] = (static_cast<int>(raw_cell) < max_valid_cell)
                ? raw_cell
                : uint16_t { 0U };
            out.colorCells[dst_idx] = ReadColorRamNibble(ram_64k, color_ram_1024, config, src_idx);
        }
    }
    return out;
}

RippedPaletteData RipPaletteAndColorTables(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config,
    const State::MapBuffer& map_cells,
    const State::ColorMapBuffer& color_cells)
{
    RippedPaletteData out;
    if (vic_registers_64 != nullptr) {
        out.vicBgColors[0] = static_cast<uint8_t>(vic_registers_64[0x21] & 0x0FU);
        out.vicBgColors[1] = static_cast<uint8_t>(vic_registers_64[0x22] & 0x0FU);
        out.vicBgColors[2] = static_cast<uint8_t>(vic_registers_64[0x23] & 0x0FU);
        out.vicBgColors[3] = static_cast<uint8_t>(vic_registers_64[0x24] & 0x0FU);
    }

    if (config.pictureRipMode) {
        out.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        out.tileColors.assign(static_cast<size_t>(kBitmapScreenCells), State::TILE_COLORS_DEFAULT);
        out.tileScreenColors.assign(static_cast<size_t>(kBitmapScreenCells), State::kDefaultScreenColor);
        if (ram_64k == nullptr) {
            return out;
        }
        const bool is_mc = IsBitmapMulticolorConfig(config);
        for (int i = 0; i < kBitmapScreenCells; ++i) {
            const size_t cell_index = static_cast<size_t>(i);
            const uint8_t screen_byte = ReadRamByte(
                ram_64k,
                static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            const uint8_t color_byte = ReadColorRamNibble(ram_64k, color_ram_1024, config, cell_index);
            out.tileScreenColors[cell_index] = screen_byte;
            out.tileColors[cell_index] = is_mc
                ? color_byte
                : static_cast<uint8_t>((screen_byte >> 4U) & 0x0FU);
        }
        return out;
    }

    if (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF)) {
        out.foregroundColorMode = static_cast<State::ForegroundColorMode>(config.foregroundColorMode);
    } else {
        out.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    }

    const size_t tile_color_count = config.useTileTable
        ? static_cast<size_t>(std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles))
        : static_cast<size_t>(State::kLegacyTileColorsCount);
    out.tileColors.assign(tile_color_count, State::TILE_COLORS_DEFAULT);

    if (config.tileOrCharColorRamAddress >= 0 && ram_64k != nullptr) {
        const uint32_t color_base = static_cast<uint32_t>(config.tileOrCharColorRamAddress);
        for (size_t i = 0U; i < out.tileColors.size(); ++i) {
            out.tileColors[i] = static_cast<uint8_t>(
                ReadRamByte(ram_64k, color_base + static_cast<uint32_t>(i)) & 0x0FU);
        }

        std::array<uint8_t, State::kLegacyTileColorsCount> char_colors { };
        for (size_t i = 0U; i < char_colors.size(); ++i) {
            char_colors[i] = static_cast<uint8_t>(
                ReadRamByte(ram_64k, color_base + static_cast<uint32_t>(i)) & 0x0FU);
        }
        out.charColors = char_colors;
    } else {
        // Reverse-scan Color RAM so the top-left occurrence of each character/tile
        // sets its guessed per-tile color (matching One Per Tile preview semantics).
        const size_t cell_count = std::min(map_cells.size(), color_cells.size());
        for (size_t i = cell_count; i > 0U; --i) {
            const size_t cell_idx = i - 1U;
            const size_t tile_idx = static_cast<size_t>(map_cells[cell_idx]);
            if (tile_idx < out.tileColors.size()) {
                out.tileColors[tile_idx] = static_cast<uint8_t>(color_cells[cell_idx] & 0x0FU);
            }
        }
    }
    return out;
}

SpriteBank RipSpritesFromViceSnapshot(
    const uint8_t* buffer_64k,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config,
    std::vector<EntityType>* out_entity_types,
    MapEntityLayer* out_entity_layer,
    std::vector<ViceSpriteMeta>* out_sprite_meta)
{
    SpriteBank bank;
    if (out_entity_types != nullptr) {
        out_entity_types->clear();
    }
    if (out_entity_layer != nullptr) {
        out_entity_layer->entities.clear();
        out_entity_layer->zones.clear();
    }
    if (out_sprite_meta != nullptr) {
        out_sprite_meta->clear();
    }
    if (buffer_64k == nullptr || vic_registers_64 == nullptr
        || config.spriteMode == ViceSpriteRipMode::kNone) {
        return bank;
    }

    bank.multicolor0 = static_cast<uint8_t>(vic_registers_64[0x25U] & 0x0FU);
    bank.multicolor1 = static_cast<uint8_t>(vic_registers_64[0x26U] & 0x0FU);

    if (config.spriteMode == ViceSpriteRipMode::kActiveVicSprites) {
        const uint8_t enable_mask = vic_registers_64[0x15U];
        const uint8_t expand_y_mask = vic_registers_64[0x17U];
        const uint8_t mc_mask = vic_registers_64[0x1CU];
        const uint8_t expand_x_mask = vic_registers_64[0x1DU];
        const uint8_t x_msb_mask = vic_registers_64[0x10U];
        // Derive the 16 KiB VIC bank from Screen RAM rather than CIA2 so sprite
        // pointers stay coherent on SEUCK ($EC00) snapshots and during bank scrubs.
        const uint32_t vic_bank_base = static_cast<uint32_t>(config.screenRamAddress) & 0xC000U;

        struct ActiveVicSpriteMeta {
            int hw_index = 0;
            int x = 0;
            int y = 0;
            bool multicolor = false;
        };
        std::vector<ActiveVicSpriteMeta> metas;
        metas.reserve(8U);
        if (out_sprite_meta != nullptr) {
            out_sprite_meta->reserve(8U);
        }

        for (int hw = 0; hw < 8; ++hw) {
            const uint8_t hw_bit = static_cast<uint8_t>(1U << static_cast<unsigned int>(hw));
            if ((enable_mask & hw_bit) == 0U) {
                continue;
            }
            const uint32_t ptr_addr = (static_cast<uint32_t>(config.screenRamAddress)
                                          + 0x03F8U + static_cast<uint32_t>(hw))
                & 0xFFFFU;
            const uint8_t ptr = buffer_64k[ptr_addr];
            const uint32_t sprite_addr = (vic_bank_base + static_cast<uint32_t>(ptr) * 64U) & 0xFFFFU;

            HardwareSprite sp;
            bool is_empty = true;
            for (size_t b = 0U; b < HardwareSprite::kPixelBytes; ++b) {
                const uint8_t pixel_byte = buffer_64k[(sprite_addr + static_cast<uint32_t>(b)) & 0xFFFFU];
                sp.pixels[b] = pixel_byte;
                if (pixel_byte != 0U) {
                    is_empty = false;
                }
            }
            sp.multicolor = (mc_mask & hw_bit) != 0U;
            sp.color = static_cast<uint8_t>(vic_registers_64[0x27U + static_cast<size_t>(hw)] & 0x0FU);
            sp.name = QStringLiteral("VIC Spr %1 ($%2)")
                          .arg(hw)
                          .arg(sprite_addr, 4, 16, QLatin1Char('0'));

            const int spr_x = static_cast<int>(vic_registers_64[static_cast<size_t>(hw) * 2U])
                | (((x_msb_mask >> static_cast<unsigned int>(hw)) & 0x01U) != 0U ? 256 : 0);
            const int spr_y = static_cast<int>(vic_registers_64[static_cast<size_t>(hw) * 2U + 1U]);
            const bool expand_x = (expand_x_mask & hw_bit) != 0U;
            const bool expand_y = (expand_y_mask & hw_bit) != 0U;

            bank.sprites.push_back(std::move(sp));
            metas.push_back(ActiveVicSpriteMeta { hw, spr_x, spr_y, bank.sprites.back().multicolor });
            if (out_sprite_meta != nullptr) {
                out_sprite_meta->push_back(ViceSpriteMeta {
                    static_cast<uint16_t>(sprite_addr),
                    hw,
                    spr_x,
                    spr_y,
                    expand_x,
                    expand_y,
                    is_empty });
            }
        }

        // Pair overlapping Hi-Res outline sprites onto Multicolor fill sprites at identical (X, Y).
        std::vector<bool> is_overlay_partner(bank.sprites.size(), false);
        if (config.autoPairSpriteOverlays) {
            for (size_t a = 0U; a < bank.sprites.size(); ++a) {
                if (!metas[a].multicolor || (metas[a].x == 0 && metas[a].y == 0)) {
                    continue;
                }
                for (size_t b = 0U; b < bank.sprites.size(); ++b) {
                    if (a == b || metas[b].multicolor || is_overlay_partner[b]) {
                        continue;
                    }
                    if (metas[a].x == metas[b].x && metas[a].y == metas[b].y) {
                        bank.sprites[a].overlaySpriteIndex = static_cast<int16_t>(b);
                        is_overlay_partner[b] = true;
                        break;
                    }
                }
            }
        }

        if (config.placeActiveSpritesAsEntities
            && out_entity_types != nullptr
            && out_entity_layer != nullptr) {
            const int tile_px_w = (!config.pictureRipMode && config.useTileTable)
                ? (std::clamp(config.tileSize.width(), 1, State::MAX_TILE_WIDTH) * 8)
                : 8;
            const int tile_px_h = (!config.pictureRipMode && config.useTileTable)
                ? (std::clamp(config.tileSize.height(), 1, State::MAX_TILE_HEIGHT) * 8)
                : 8;
            const int map_w = config.pictureRipMode
                ? 40
                : std::clamp(config.mapSize.width(), 1, State::kMaxMapDim);
            const int map_h = config.pictureRipMode
                ? 25
                : std::clamp(config.mapSize.height(), 1, State::kMaxMapDim);

            for (size_t sprite_index = 0U; sprite_index < bank.sprites.size(); ++sprite_index) {
                if (is_overlay_partner[sprite_index]) {
                    continue;
                }
                const ActiveVicSpriteMeta& meta = metas[sprite_index];
                EntityType et;
                et.typeId = static_cast<uint8_t>(out_entity_types->size());
                et.name = QStringLiteral("VicSprite%1").arg(meta.hw_index);
                et.color = EntityType::defaultColor(et.typeId);
                et.spriteIndex = static_cast<int16_t>(sprite_index);
                et.paramCount = 0U;
                out_entity_types->push_back(et);

                // Place visible sprites at their character/tile cell (C64 border origin: X=24, Y=50).
                if (meta.x >= 12 && meta.x < 344 && meta.y >= 30 && meta.y < 250) {
                    const int cell_x = ProjectVicCoordToCell(
                        meta.x,
                        kVicBorderOriginX,
                        kVicSpriteCenterOffsetX,
                        tile_px_w,
                        map_w);
                    const int cell_y = ProjectVicCoordToCell(
                        meta.y,
                        kVicBorderOriginY,
                        kVicSpriteCenterOffsetY,
                        tile_px_h,
                        map_h);
                    MapEntity ent;
                    ent.x = static_cast<uint16_t>(cell_x);
                    ent.y = static_cast<uint16_t>(cell_y);
                    ent.typeId = et.typeId;
                    out_entity_layer->entities.push_back(ent);
                }
            }
        }
        return bank;
    }

    // ViceSpriteRipMode::kRamBank: rip N contiguous 64-byte aligned blocks from `spriteBankAddress`.
    const int count = std::clamp(config.spriteCount, 1, static_cast<int>(SpriteBank::kMaxSprites));
    const uint8_t bg_color = static_cast<uint8_t>(vic_registers_64[0x21U] & 0x0FU);
    uint8_t default_color = static_cast<uint8_t>(vic_registers_64[0x27U] & 0x0FU);
    if (default_color == bg_color) {
        default_color = (bg_color == 1U) ? 14U : 1U;
    }

    bank.sprites.reserve(static_cast<size_t>(count));
    if (out_sprite_meta != nullptr) {
        out_sprite_meta->reserve(static_cast<size_t>(count));
    }
    for (int i = 0; i < count; ++i) {
        const uint32_t addr = (static_cast<uint32_t>(config.spriteBankAddress)
                                  + static_cast<uint32_t>(i) * 64U)
            & 0xFFFFU;
        HardwareSprite sp;
        bool is_empty = true;
        for (size_t b = 0U; b < HardwareSprite::kPixelBytes; ++b) {
            const uint8_t pixel_byte = buffer_64k[(addr + static_cast<uint32_t>(b)) & 0xFFFFU];
            sp.pixels[b] = pixel_byte;
            if (pixel_byte != 0U) {
                is_empty = false;
            }
        }
        sp.multicolor = config.spriteBankMulticolor;
        sp.color = default_color;
        sp.name = QStringLiteral("Spr %1 ($%2)")
                      .arg(i)
                      .arg(addr, 4, 16, QLatin1Char('0'));
        bank.sprites.push_back(std::move(sp));
        if (out_sprite_meta != nullptr) {
            out_sprite_meta->push_back(ViceSpriteMeta {
                static_cast<uint16_t>(addr),
                -1,
                0,
                0,
                false,
                false,
                is_empty });
        }
    }
    return bank;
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
        const bool is_mc = IsBitmapMulticolorConfig(config);
        const State::CharacterMode target_mode = is_mc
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

        std::vector<EntityType> ripped_types;
        MapEntityLayer ripped_layer;
        SpriteBank ripped_sprites = RipSpritesFromViceSnapshot(
            buffer_64k,
            vic_registers_64,
            config,
            config.placeActiveSpritesAsEntities ? &ripped_types : nullptr,
            config.placeActiveSpritesAsEntities ? &ripped_layer : nullptr);
        state.setSpriteBankDirect(std::move(ripped_sprites));
        if (config.placeActiveSpritesAsEntities && !ripped_types.empty()) {
            state.setEntityDataDirect(
                std::move(ripped_types),
                std::vector<MapEntityLayer> { std::move(ripped_layer) });
        } else {
            state.setEntityDataDirect({ }, { });
        }

        ImportReport report;
        report.bytesRead = 8000 + 1000 + (is_mc ? 1000 : 0)
            + static_cast<qint64>(state.spriteBank().sprites.size() * HardwareSprite::kAlignedBytes);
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

    std::vector<EntityType> ripped_types;
    MapEntityLayer ripped_layer;
    SpriteBank ripped_sprites = RipSpritesFromViceSnapshot(
        buffer_64k,
        vic_registers_64,
        config,
        config.placeActiveSpritesAsEntities ? &ripped_types : nullptr,
        config.placeActiveSpritesAsEntities ? &ripped_layer : nullptr);
    state.setSpriteBankDirect(std::move(ripped_sprites));
    if (config.placeActiveSpritesAsEntities && !ripped_types.empty()) {
        state.setEntityDataDirect(
            std::move(ripped_types),
            std::vector<MapEntityLayer> { std::move(ripped_layer) });
    } else {
        state.setEntityDataDirect({ }, { });
    }

    ImportReport report;
    report.bytesRead = static_cast<qint64>(
        charset.size()
        + map_cells_count
        + state.spriteBank().sprites.size() * HardwareSprite::kAlignedBytes);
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
    const ViceRipConfig& cfg = recipe.config;
    const bool is_bitmap = cfg.pictureRipMode;
    const int serialized_char_mode = is_bitmap
        ? (IsBitmapMulticolorConfig(cfg) ? 1 : 0)
        : std::clamp(static_cast<int>(cfg.characterMode), 0, 2);

    // Translate State::ForegroundColorMode (GLOBAL=0, PER_CHAR=2) into the
    // legacy v1 UI combo index (0=PER_CHAR, 2=GLOBAL) so v1 and v2 presets stay compatible.
    const State::ForegroundColorMode fg_enum = (cfg.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF))
        ? static_cast<State::ForegroundColorMode>(cfg.foregroundColorMode)
        : State::FOREGROUND_COLOR_PER_CHAR;
    const int legacy_fg_mode = LegacyComboIndexForForegroundMode(fg_enum);

    int legacy_sprite_mode = static_cast<int>(ViceSpriteRipMode::kNone);
    if (recipe.importSprites && cfg.spriteMode != ViceSpriteRipMode::kNone) {
        legacy_sprite_mode = (cfg.spriteMode == ViceSpriteRipMode::kRamBank)
            ? static_cast<int>(ViceSpriteRipMode::kRamBank)
            : static_cast<int>(ViceSpriteRipMode::kActiveVicSprites);
    }

    const bool use_tile_table = !is_bitmap && cfg.useTileTable;
    const bool map_source_custom = !is_bitmap && (cfg.mapRamAddress >= 0);

    QJsonObject obj;
    obj.insert(QStringLiteral("schemaVersion"), ViceRipRecipe::kCurrentSchemaVersion);

    // Legacy 16 keys (preserved verbatim for v1 Preferences compatibility).
    obj.insert(QStringLiteral("charsetAddr"), static_cast<int>(cfg.charsetOrBitmapAddress));
    obj.insert(QStringLiteral("screenAddr"), static_cast<int>(cfg.screenRamAddress));
    obj.insert(QStringLiteral("charMode"), serialized_char_mode);
    obj.insert(QStringLiteral("fgMode"), legacy_fg_mode);
    obj.insert(QStringLiteral("pictureRip"), is_bitmap);
    obj.insert(
        QStringLiteral("colorAddr"),
        (cfg.colorRamAddress >= 0) ? std::clamp(cfg.colorRamAddress, 0, 0xFFFF) : -1);
    obj.insert(QStringLiteral("useTileTable"), use_tile_table);
    obj.insert(QStringLiteral("tileTableAddr"), static_cast<int>(cfg.tileTableAddress));
    obj.insert(QStringLiteral("tileW"), std::clamp(cfg.tileSize.width(), 1, State::MAX_TILE_WIDTH));
    obj.insert(QStringLiteral("tileH"), std::clamp(cfg.tileSize.height(), 1, State::MAX_TILE_HEIGHT));
    obj.insert(QStringLiteral("tileCount"), std::clamp(cfg.tileCount, 1, State::kMaxArbitraryTiles));
    obj.insert(QStringLiteral("spriteMode"), legacy_sprite_mode);
    obj.insert(QStringLiteral("spriteBankAddr"), static_cast<int>(cfg.spriteBankAddress));
    obj.insert(
        QStringLiteral("spriteCount"),
        std::clamp(cfg.spriteCount, 1, static_cast<int>(SpriteBank::kMaxSprites)));
    obj.insert(QStringLiteral("spriteMulticolor"), cfg.spriteBankMulticolor);
    obj.insert(QStringLiteral("spriteEntities"), recipe.importEntities);

    // Extended tile/material/map/sprite keys.
    obj.insert(QStringLiteral("tileLayout"), static_cast<int>(cfg.tileLayout));
    obj.insert(
        QStringLiteral("tileColorAddr"),
        (cfg.tileOrCharColorRamAddress >= 0) ? std::clamp(cfg.tileOrCharColorRamAddress, 0, 0xFFFF) : -1);
    obj.insert(
        QStringLiteral("materialsAddr"),
        (cfg.charMaterialsRamAddress >= 0) ? std::clamp(cfg.charMaterialsRamAddress, 0, 0xFFFF) : -1);
    obj.insert(QStringLiteral("materialsHighNibble"), cfg.charMaterialsHighNibble);
    obj.insert(QStringLiteral("mapSourceCustom"), map_source_custom);
    obj.insert(
        QStringLiteral("mapAddr"),
        map_source_custom ? std::clamp(cfg.mapRamAddress, 0, 0xFFFF) : 0xE000);
    obj.insert(QStringLiteral("mapWidth"), std::clamp(cfg.mapSize.width(), 1, State::kMaxMapDim));
    obj.insert(QStringLiteral("mapHeight"), std::clamp(cfg.mapSize.height(), 1, State::kMaxMapDim));
    obj.insert(QStringLiteral("mapLayout"), static_cast<int>(cfg.mapLayout));
    obj.insert(QStringLiteral("map16BitLE"), cfg.map16BitLE);
    obj.insert(QStringLiteral("autoPairOverlays"), recipe.autoPairOverlays);

    // Schema v2 fields.
    obj.insert(QStringLiteral("ramBank"), std::clamp(cfg.ramBank, 0, kMaxC128RamBanks - 1));
    obj.insert(QStringLiteral("importSprites"), recipe.importSprites);
    obj.insert(QStringLiteral("importEntities"), recipe.importEntities);
    obj.insert(QStringLiteral("spriteSourceMode"), static_cast<int>(cfg.spriteMode));

    if (cfg.mapCropRect.has_value()) {
        const QRect norm = cfg.mapCropRect->normalized();
        if (norm.width() > 0 && norm.height() > 0) {
            QJsonObject crop_obj;
            crop_obj.insert(QStringLiteral("x"), norm.x());
            crop_obj.insert(QStringLiteral("y"), norm.y());
            crop_obj.insert(QStringLiteral("w"), norm.width());
            crop_obj.insert(QStringLiteral("h"), norm.height());
            obj.insert(QStringLiteral("mapCropRect"), crop_obj);
        }
    }

    const VicePaletteOverrides& pal = recipe.paletteOverrides;
    if (pal.vicBgColors.has_value()
        || pal.spriteMulticolors.has_value()
        || pal.globalForeground.has_value()) {
        QJsonObject pal_obj;
        if (pal.vicBgColors.has_value()) {
            pal_obj.insert(QStringLiteral("d021"), static_cast<int>((*pal.vicBgColors)[0] & 0x0FU));
            pal_obj.insert(QStringLiteral("d022"), static_cast<int>((*pal.vicBgColors)[1] & 0x0FU));
            pal_obj.insert(QStringLiteral("d023"), static_cast<int>((*pal.vicBgColors)[2] & 0x0FU));
            pal_obj.insert(QStringLiteral("d024"), static_cast<int>((*pal.vicBgColors)[3] & 0x0FU));
        }
        if (pal.spriteMulticolors.has_value()) {
            pal_obj.insert(QStringLiteral("d025"), static_cast<int>((*pal.spriteMulticolors)[0] & 0x0FU));
            pal_obj.insert(QStringLiteral("d026"), static_cast<int>((*pal.spriteMulticolors)[1] & 0x0FU));
        }
        if (pal.globalForeground.has_value()) {
            pal_obj.insert(QStringLiteral("globalFg"), static_cast<int>(*pal.globalForeground & 0x0FU));
        }
        obj.insert(QStringLiteral("paletteOverrides"), pal_obj);
    }

    return obj;
}

QByteArray SerializeViceRipRecipeJson(const ViceRipRecipe& recipe, bool compact)
{
    const QJsonDocument doc(SerializeViceRipRecipe(recipe));
    return doc.toJson(compact ? QJsonDocument::Compact : QJsonDocument::Indented);
}

Result<ViceRipRecipe> DeserializeViceRipRecipe(const QJsonObject& obj)
{
    // Unversioned legacy Preferences presets omit schemaVersion and parse as v1.
    int schema_version = 1;
    if (obj.contains(QStringLiteral("schemaVersion"))) {
        const QJsonValue version_val = obj.value(QStringLiteral("schemaVersion"));
        if (!version_val.isDouble()) {
            return Result<ViceRipRecipe>::err(
                ErrorCode::UnsupportedVersion,
                QStringLiteral("Invalid non-numeric schemaVersion in VICE rip recipe"));
        }
        schema_version = version_val.toInt(-1);
        if (schema_version < 1 || schema_version > ViceRipRecipe::kCurrentSchemaVersion) {
            return Result<ViceRipRecipe>::err(
                ErrorCode::UnsupportedVersion,
                QStringLiteral("Unsupported VICE rip recipe schemaVersion (%1)").arg(schema_version));
        }
    }

    ViceRipRecipe recipe;
    ViceRipConfig& cfg = recipe.config;

    cfg.ramBank = std::clamp(obj.value(QStringLiteral("ramBank")).toInt(0), 0, kMaxC128RamBanks - 1);
    cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
        std::clamp(obj.value(QStringLiteral("charsetAddr")).toInt(0x2000), 0, 0xFFFF));
    cfg.screenRamAddress = static_cast<uint16_t>(
        std::clamp(obj.value(QStringLiteral("screenAddr")).toInt(0x0400), 0, 0xFFFF));

    const bool picture_rip = obj.value(QStringLiteral("pictureRip")).toBool(false);
    cfg.pictureRipMode = picture_rip;

    const int raw_char_mode = obj.value(QStringLiteral("charMode")).toInt(0);
    if (picture_rip) {
        const bool is_mc = (raw_char_mode == 1)
            || (raw_char_mode == static_cast<int>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        cfg.characterMode = static_cast<uint8_t>(
            is_mc ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
    } else {
        cfg.characterMode = static_cast<uint8_t>(std::clamp(raw_char_mode, 0, 2));
    }

    // Legacy v1 JSON stores UI combo indices (0=PER_CHAR, 1=PER_TILE, 2=GLOBAL,
    // 3=PER_CHAR_DEF); swap 0 <-> 2 back into State::ForegroundColorMode values.
    const int raw_fg_mode = std::clamp(obj.value(QStringLiteral("fgMode")).toInt(0), 0, 3);
    cfg.foregroundColorMode = static_cast<uint8_t>(ForegroundModeForLegacyComboIndex(raw_fg_mode));

    const int raw_color_addr = obj.value(QStringLiteral("colorAddr")).toInt(-1);
    cfg.colorRamAddress = (raw_color_addr >= 0) ? std::clamp(raw_color_addr, 0, 0xFFFF) : -1;

    cfg.useTileTable = !picture_rip && obj.value(QStringLiteral("useTileTable")).toBool(false);
    cfg.tileTableAddress = static_cast<uint16_t>(
        std::clamp(obj.value(QStringLiteral("tileTableAddr")).toInt(0), 0, 0xFFFF));
    const int default_tile_dim = cfg.useTileTable ? 2 : 1;
    const int tile_w = std::clamp(obj.value(QStringLiteral("tileW")).toInt(default_tile_dim), 1, State::MAX_TILE_WIDTH);
    const int tile_h = std::clamp(obj.value(QStringLiteral("tileH")).toInt(default_tile_dim), 1, State::MAX_TILE_HEIGHT);
    cfg.tileSize = QSize(tile_w, tile_h);
    cfg.tileCount = std::clamp(obj.value(QStringLiteral("tileCount")).toInt(64), 1, State::kMaxArbitraryTiles);
    cfg.tileLayout = static_cast<ViceTileLayout>(
        std::clamp(obj.value(QStringLiteral("tileLayout")).toInt(0), 0, 3));

    const int raw_tile_color_addr = obj.value(QStringLiteral("tileColorAddr")).toInt(-1);
    cfg.tileOrCharColorRamAddress = (raw_tile_color_addr >= 0)
        ? std::clamp(raw_tile_color_addr, 0, 0xFFFF)
        : -1;
    const int raw_materials_addr = obj.value(QStringLiteral("materialsAddr")).toInt(-1);
    cfg.charMaterialsRamAddress = (raw_materials_addr >= 0)
        ? std::clamp(raw_materials_addr, 0, 0xFFFF)
        : -1;
    cfg.charMaterialsHighNibble = obj.value(QStringLiteral("materialsHighNibble")).toBool(false);

    const bool map_source_custom = !picture_rip && obj.value(QStringLiteral("mapSourceCustom")).toBool(false);
    cfg.mapLayout = static_cast<ViceMapLayout>(
        std::clamp(obj.value(QStringLiteral("mapLayout")).toInt(0), 0, 2));
    cfg.map16BitLE = obj.value(QStringLiteral("map16BitLE")).toBool(false);
    if (picture_rip) {
        cfg.mapRamAddress = -1;
        cfg.mapSize = QSize(40, 25);
    } else if (map_source_custom) {
        cfg.mapRamAddress = std::clamp(obj.value(QStringLiteral("mapAddr")).toInt(0xE000), 0, 0xFFFF);
        cfg.mapSize = QSize(
            std::clamp(obj.value(QStringLiteral("mapWidth")).toInt(16), 1, State::kMaxMapDim),
            std::clamp(obj.value(QStringLiteral("mapHeight")).toInt(25), 1, State::kMaxMapDim));
    } else {
        cfg.mapRamAddress = -1;
        if (obj.contains(QStringLiteral("mapWidth")) && obj.contains(QStringLiteral("mapHeight"))) {
            cfg.mapSize = QSize(
                std::clamp(obj.value(QStringLiteral("mapWidth")).toInt(40), 1, State::kMaxMapDim),
                std::clamp(obj.value(QStringLiteral("mapHeight")).toInt(25), 1, State::kMaxMapDim));
        } else if (cfg.useTileTable) {
            cfg.mapSize = QSize(std::max(1, 40 / tile_w), std::max(1, 25 / tile_h));
        } else {
            cfg.mapSize = QSize(40, 25);
        }
    }

    const int raw_sprite_mode = std::clamp(obj.value(QStringLiteral("spriteMode")).toInt(0), 0, 2);
    if (schema_version >= 2 && obj.contains(QStringLiteral("importSprites"))) {
        recipe.importSprites = obj.value(QStringLiteral("importSprites")).toBool(raw_sprite_mode != 0);
    } else {
        recipe.importSprites = (raw_sprite_mode != static_cast<int>(ViceSpriteRipMode::kNone));
    }
    if (schema_version >= 2 && obj.contains(QStringLiteral("spriteSourceMode"))) {
        cfg.spriteMode = static_cast<ViceSpriteRipMode>(
            std::clamp(obj.value(QStringLiteral("spriteSourceMode")).toInt(raw_sprite_mode), 0, 2));
    } else {
        cfg.spriteMode = static_cast<ViceSpriteRipMode>(raw_sprite_mode);
    }

    cfg.spriteBankAddress = static_cast<uint16_t>(
        std::clamp(obj.value(QStringLiteral("spriteBankAddr")).toInt(0x2000), 0, 0xFFFF));
    cfg.spriteCount = std::clamp(
        obj.value(QStringLiteral("spriteCount")).toInt(16),
        1,
        static_cast<int>(SpriteBank::kMaxSprites));
    cfg.spriteBankMulticolor = obj.value(QStringLiteral("spriteMulticolor")).toBool(false);

    const bool entities = (schema_version >= 2 && obj.contains(QStringLiteral("importEntities")))
        ? obj.value(QStringLiteral("importEntities")).toBool(false)
        : obj.value(QStringLiteral("spriteEntities")).toBool(false);
    recipe.importEntities = entities;
    cfg.placeActiveSpritesAsEntities = entities;

    const bool auto_pair = obj.value(QStringLiteral("autoPairOverlays")).toBool(true);
    recipe.autoPairOverlays = auto_pair;
    cfg.autoPairSpriteOverlays = auto_pair;

    if (obj.value(QStringLiteral("mapCropRect")).isObject()) {
        const QJsonObject crop_obj = obj.value(QStringLiteral("mapCropRect")).toObject();
        const int crop_x = crop_obj.value(QStringLiteral("x")).toInt(0);
        const int crop_y = crop_obj.value(QStringLiteral("y")).toInt(0);
        const int crop_w = crop_obj.value(QStringLiteral("w")).toInt(0);
        const int crop_h = crop_obj.value(QStringLiteral("h")).toInt(0);
        if (crop_w > 0 && crop_h > 0) {
            cfg.mapCropRect = QRect(
                std::clamp(crop_x, 0, State::kMaxMapDim - 1),
                std::clamp(crop_y, 0, State::kMaxMapDim - 1),
                std::clamp(crop_w, 1, State::kMaxMapDim),
                std::clamp(crop_h, 1, State::kMaxMapDim));
        }
    }

    if (obj.value(QStringLiteral("paletteOverrides")).isObject()) {
        const QJsonObject pal_obj = obj.value(QStringLiteral("paletteOverrides")).toObject();
        if (pal_obj.contains(QStringLiteral("d021"))
            || pal_obj.contains(QStringLiteral("d022"))
            || pal_obj.contains(QStringLiteral("d023"))
            || pal_obj.contains(QStringLiteral("d024"))) {
            recipe.paletteOverrides.vicBgColors = std::array<uint8_t, 4> {
                ReadClampedColorNibble(pal_obj, QStringLiteral("d021"), 0U),
                ReadClampedColorNibble(pal_obj, QStringLiteral("d022"), 0U),
                ReadClampedColorNibble(pal_obj, QStringLiteral("d023"), 0U),
                ReadClampedColorNibble(pal_obj, QStringLiteral("d024"), 0U),
            };
        }
        if (pal_obj.contains(QStringLiteral("d025"))
            || pal_obj.contains(QStringLiteral("d026"))) {
            recipe.paletteOverrides.spriteMulticolors = std::array<uint8_t, 2> {
                ReadClampedColorNibble(pal_obj, QStringLiteral("d025"), 0U),
                ReadClampedColorNibble(pal_obj, QStringLiteral("d026"), 0U),
            };
        }
        if (pal_obj.contains(QStringLiteral("globalFg"))) {
            recipe.paletteOverrides.globalForeground = ReadClampedColorNibble(
                pal_obj,
                QStringLiteral("globalFg"),
                State::TILE_COLORS_DEFAULT);
        }
    }

    return Result<ViceRipRecipe>::ok(std::move(recipe));
}

Result<ViceRipRecipe> DeserializeViceRipRecipeJson(const QByteArray& json_bytes)
{
    QJsonParseError parse_error { };
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError) {
        return Result<ViceRipRecipe>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("Malformed VICE rip recipe JSON: %1").arg(parse_error.errorString()));
    }
    if (!doc.isObject()) {
        return Result<ViceRipRecipe>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("VICE rip recipe JSON root must be an object"));
    }
    return DeserializeViceRipRecipe(doc.object());
}

} // namespace vchar64::vice
