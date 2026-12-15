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

/**
 * @file viceripper.h
 * @brief Modular headless VICE snapshot asset rippers, configuration types, and
 *        versioned v1/v2 `.vchar64vice.json` recipe codec (`vchar64_vice`).
 *
 * Provides pure stage-level extraction functions (`RipCharsetBytes`,
 * `RipTilesetTable`, `RipCharMaterials`, `RipMapBuffers`,
 * `RipPaletteAndColorTables`, `RipSpritesFromViceSnapshot`) composed by both
 * full-snapshot `RipFromViceSnapshot()` and incremental `ViceRipSession`.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <QByteArray>
#include <QJsonObject>
#include <QRect>
#include <QSize>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "state.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

/** @brief Strategy for ripping C64 hardware sprites from a VICE `.vsf` snapshot. */
enum class ViceSpriteRipMode : uint8_t {
    kNone = 0, /**< Do not import sprites from the snapshot. */
    kActiveVicSprites = 1, /**< Rip enabled VIC-II sprites (`$D015`, `$D01C`, `$D025–$D02E`, Screen `+$03F8..$03FF`). */
    kRamBank = 2, /**< Rip contiguous 64-byte aligned sprites from `spriteBankAddress`. */
};

/** @brief Byte layout of multi-character tile definitions inside C64 RAM. */
enum class ViceTileLayout : uint8_t {
    kInterleavedRowMajor = 0, /**< Contiguous `W*H` bytes per tile, row-major top-to-bottom. */
    kInterleavedRowMajorFlipY = 1, /**< Contiguous `W*H` bytes per tile, row-major bottom-to-top (e.g., Rambo). */
    kInterleavedColMajor = 2, /**< Contiguous `W*H` bytes per tile, column-major left-to-right. */
    kPlanarRowMajor = 3, /**< Planar lookup tables: `numTiles` bytes for `(0,0)`, then `(1,0)`, ... */
};

/** @brief Memory layout of screen/level map cells inside C64 RAM. */
enum class ViceMapLayout : uint8_t {
    kRowMajor = 0, /**< Standard row-major top-to-bottom (`y * mapW + x`). */
    kRowMajorFlipY = 1, /**< Row-major bottom-to-top (`(mapH - 1 - y) * mapW + x`). */
    kColumnMajor = 2, /**< Column-major left-to-right (`x * mapH + y`, e.g., horizontal scrollers). */
};

/**
 * @brief Hardware metadata parallel to `SpriteBank::sprites` returned by
 *        `RipSpritesFromViceSnapshot()`.
 */
struct ViceSpriteMeta {
    uint16_t ramAddress = 0x0000U; /**< 16-bit C64 RAM address of the 64-byte sprite block. */
    int hwIndex = -1; /**< Hardware sprite index (`0..7`) in `kActiveVicSprites`, or `-1` in `kRamBank`. */
    int vicX = 0; /**< 9-bit VIC-II hardware X coordinate (`$D000 + 2*hw` + `$D010` MSB), `0` in `kRamBank`. */
    int vicY = 0; /**< 8-bit VIC-II hardware Y coordinate (`$D001 + 2*hw`), `0` in `kRamBank`. */
    bool expandX = false; /**< True if `$D01D` bit `hw` (2x horizontal expansion) is set. */
    bool expandY = false; /**< True if `$D017` bit `hw` (2x vertical expansion) is set. */
    bool isEmpty = true; /**< True if all 63 pixel bytes (`pixels[0..62]`) are zero. */

    [[nodiscard]] bool operator==(const ViceSpriteMeta&) const = default;
};

/**
 * @brief Parameters for ripping charsets, screen maps, tile tables, 40x25
 *        bitmaps, hardware sprites, and sprite entities from a parsed VICE
 *        64 KiB snapshot bank at arbitrary byte offsets.
 */
struct ViceRipConfig {
    int ramBank = 0; /**< C128 RAM bank index (`0..3`, clamped to `[0, snapshot.ramBankCount() - 1]`). */
    uint16_t charsetOrBitmapAddress = 0x2000U; /**< 16-bit C64 RAM base address for charset or 8 KiB bitmap data. */
    uint16_t screenRamAddress = 0x0400U; /**< 16-bit C64 RAM base address for Screen RAM (and sprite pointers at `+$03F8..$03FF`). */
    int32_t colorRamAddress = -1; /**< Negative reads hardware `$D800` Color RAM; `0..0xFFFF` reads color bytes from the 64 KiB RAM dump. */
    uint8_t characterMode = 0U; /**< `State::CharacterMode` enumerator value. */
    uint8_t foregroundColorMode = 2U; /**< `State::ForegroundColorMode` enumerator value. */
    bool pictureRipMode = false; /**< True rips a 40x25 Bitmap Hi-Res or Bitmap Multicolor screen. */
    bool useTileTable = false; /**< True rips an Arbitrary `1x1..32x32` tile table from `tileTableAddress`. */
    uint16_t tileTableAddress = 0x0000U;
    QSize tileSize { 1, 1 };
    int tileCount = 64; /**< Number of tiles to rip in Arbitrary Tile Table mode (`1..1,024`). */
    ViceTileLayout tileLayout = ViceTileLayout::kInterleavedRowMajor;
    int32_t tileOrCharColorRamAddress = -1; /**< Optional RAM address (`0..0xFFFF`) for `One Per Tile` (`tileCount` B) or `Per Char (Charset)` (`256` B) 4-bit colors. */
    int32_t charMaterialsRamAddress = -1; /**< Optional RAM address (`0..0xFFFF`) for `256` 4-bit character materials (`0..15`). */
    bool charMaterialsHighNibble = false; /**< When true, reads `(byte >> 4) & 0x0F` from `charMaterialsRamAddress`. */
    int32_t mapRamAddress = -1; /**< Negative reads map cells from `screenRamAddress`; `0..0xFFFF` reads map cells independently from the 64 KiB RAM dump. */
    ViceMapLayout mapLayout = ViceMapLayout::kRowMajor;
    bool map16BitLE = false; /**< When true, reads 2-byte little-endian map cell indices instead of 1-byte indices. */
    QSize mapSize { 40, 25 };
    std::optional<QRect> mapCropRect; /**< Non-destructive tile-coordinate sub-region crop applied at finalize time. */
    ViceSpriteRipMode spriteMode = ViceSpriteRipMode::kNone;
    uint16_t spriteBankAddress = 0x2000U;
    int spriteCount = 16; /**< Number of 64-byte blocks to rip in `kRamBank` mode (`1..256`). */
    bool spriteBankMulticolor = false; /**< Hi-Res (`false`) or Multicolor (`true`) for `kRamBank`. */
    bool placeActiveSpritesAsEntities = false; /**< In `kActiveVicSprites`, place sprites on the map as linked entities. */
    bool autoPairSpriteOverlays = true; /**< In `kActiveVicSprites`, pair overlapping Hi-Res outlines onto Multicolor bodies. */

    [[nodiscard]] bool operator==(const ViceRipConfig&) const = default;
};

/** @brief Optional user or 6502-discovered VIC-II palette register overrides (`$D021`–`$D026` and global FG). */
struct VicePaletteOverrides {
    std::optional<std::array<uint8_t, 4>> vicBgColors; /**< Optional override for `$D021`..`$D024`. */
    std::optional<std::array<uint8_t, 2>> spriteMulticolors; /**< Optional override for `$D025`..`$D026`. */
    std::optional<uint8_t> globalForeground; /**< Optional override for global `State::PEN_FOREGROUND` (`0..15`). */

    [[nodiscard]] bool operator==(const VicePaletteOverrides&) const = default;
};

/**
 * @brief Complete shareable VICE extraction recipe (`Preferences` presets and `.vchar64vice.json` files).
 *
 * Schema v2 preserves all 16 legacy v1 preset JSON keys as a strict superset so
 * existing user presets load losslessly. In particular, JSON `fgMode` persists
 * the legacy UI combo index (`0=PER_CHAR, 1=PER_TILE, 2=GLOBAL, 3=PER_CHAR_DEF`)
 * rather than raw `State::ForegroundColorMode` values (where `GLOBAL == 0` and
 * `PER_CHAR == 2`), translating `0 <-> 2` via `ForegroundModeForLegacyComboIndex()`
 * and `LegacyComboIndexForForegroundMode()`, and writes `spriteMode: 0` when
 * `!importSprites`.
 */
struct ViceRipRecipe {
    static constexpr int kCurrentSchemaVersion = 2;

    ViceRipConfig config { };
    VicePaletteOverrides paletteOverrides { };
    bool importSprites = false;
    bool importEntities = false;
    bool autoPairOverlays = true;

    [[nodiscard]] bool operator==(const ViceRipRecipe&) const = default;
};

/** @brief Output of `RipTilesetTable()` for incremental `State::setTileTableDirect()` updates. */
struct RippedTilesetData {
    State::TileProperties tileProperties { };
    std::vector<uint16_t> tileTable;
};

/** @brief Output of `RipMapBuffers()` for incremental `State::replaceActiveMapDirect()` updates. */
struct RippedMapData {
    QSize mapSize { 40, 25 };
    State::MapBuffer mapCells;
    State::ColorMapBuffer colorCells;
    State::ScreenColorMapBuffer screenColorCells;
};

/** @brief Output of `RipPaletteAndColorTables()` for incremental palette/color stage updates. */
struct RippedPaletteData {
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U }; /**< `$D021`..`$D024` masked `& 0x0FU`. */
    State::TileColorsBuffer tileColors;
    State::TileScreenColorsBuffer tileScreenColors;
    std::optional<std::array<uint8_t, State::kLegacyTileColorsCount>> charColors;
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
};

/** @brief Returns a copy of `rawVicRegisters` with any active `$D021`–`$D026` overrides applied (`& 0x0FU`). */
[[nodiscard]] std::array<uint8_t, 64> ApplyPaletteOverridesToVicRegisters(
    const std::array<uint8_t, 64>& rawVicRegisters,
    const VicePaletteOverrides& overrides) noexcept;

/** @brief Returns the active global foreground pen (`& 0x0FU`), or `State::TILE_COLORS_DEFAULT` if unset. */
[[nodiscard]] uint8_t EffectiveGlobalForeground(const VicePaletteOverrides& overrides) noexcept;

/**
 * @brief Maps a legacy v1 JSON/UI `fgMode` combo index (`0=PER_CHAR, 1=PER_TILE,
 *        2=GLOBAL, 3=PER_CHAR_DEF`) to `State::ForegroundColorMode`.
 *
 * Performs the `0 <-> 2` translation required because `State::ForegroundColorMode`
 * enumerates `GLOBAL = 0, PER_TILE = 1, PER_CHAR = 2, PER_CHAR_DEF = 3`.
 */
[[nodiscard]] constexpr State::ForegroundColorMode ForegroundModeForLegacyComboIndex(int comboIndex) noexcept
{
    switch (comboIndex) {
    case 0:
        return State::FOREGROUND_COLOR_PER_CHAR;
    case 1:
        return State::FOREGROUND_COLOR_PER_TILE;
    case 3:
        return State::FOREGROUND_COLOR_PER_CHAR_DEF;
    default:
        return State::FOREGROUND_COLOR_GLOBAL;
    }
}

/**
 * @brief Maps `State::ForegroundColorMode` back to the legacy v1 JSON/UI `fgMode`
 *        combo index (`0..3`), translating `GLOBAL (0) -> 2` and `PER_CHAR (2) -> 0`.
 */
[[nodiscard]] constexpr int LegacyComboIndexForForegroundMode(State::ForegroundColorMode mode) noexcept
{
    switch (mode) {
    case State::FOREGROUND_COLOR_PER_CHAR:
        return 0;
    case State::FOREGROUND_COLOR_PER_TILE:
        return 1;
    case State::FOREGROUND_COLOR_PER_CHAR_DEF:
        return 3;
    case State::FOREGROUND_COLOR_GLOBAL:
    default:
        return 2;
    }
}

/** @brief Returns `true` when `config`'s charset or screen address requires unaligned RAM addressing. */
[[nodiscard]] bool RecipeRequiresUnalignedAddresses(const ViceRipConfig& config) noexcept;

/** @brief Resolves the linear RAM cell index for visual map coordinate `(x, y)` under `layout`. */
[[nodiscard]] constexpr size_t MapSourceCellIndex(
    int x,
    int y,
    int mapW,
    int mapH,
    ViceMapLayout layout) noexcept
{
    switch (layout) {
    case ViceMapLayout::kRowMajorFlipY:
        return static_cast<size_t>(mapH - 1 - y) * static_cast<size_t>(mapW)
            + static_cast<size_t>(x);
    case ViceMapLayout::kColumnMajor:
        return static_cast<size_t>(x) * static_cast<size_t>(mapH)
            + static_cast<size_t>(y);
    case ViceMapLayout::kRowMajor:
    default:
        return static_cast<size_t>(y) * static_cast<size_t>(mapW)
            + static_cast<size_t>(x);
    }
}

/** @brief Extracts 2,048 charset bytes (Text/ECM) or 8,000 bitmap bytes (`pictureRipMode`) from `ram64k`. */
[[nodiscard]] State::CharsetBuffer RipCharsetBytes(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

/** @brief Extracts `TileProperties` and `_tileTable` (1,000 Bitmap cells, Arbitrary tile table, or 1x1 Formulaic). */
[[nodiscard]] RippedTilesetData RipTilesetTable(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

/** @brief Extracts 256 4-bit character materials from `charMaterialsRamAddress` (empty when `< 0`). */
[[nodiscard]] std::vector<uint8_t> RipCharMaterials(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

/** @brief Extracts map cells, `$D800` color map, and Bitmap Screen RAM color map from `ram64k` / `colorRam1024`. */
[[nodiscard]] RippedMapData RipMapBuffers(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const ViceRipConfig& config);

/** @brief Extracts `$D021`–`$D024`, tile colors (explicit RAM or reverse-guessed from `mapCells`/`colorCells`), Bitmap screen colors, and optional per-char colors. */
[[nodiscard]] RippedPaletteData RipPaletteAndColorTables(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const uint8_t* vicRegisters64,
    const ViceRipConfig& config,
    const State::MapBuffer& mapCells,
    const State::ColorMapBuffer& colorCells);

/**
 * @brief Extracts hardware sprites (and optional linked map entities and per-sprite
 *        `ViceSpriteMeta` telemetry) from a parsed 64 KiB VICE RAM bank and
 *        64-byte VIC-II register file.
 */
[[nodiscard]] SpriteBank RipSpritesFromViceSnapshot(
    const uint8_t* buffer64k,
    const uint8_t* vicRegisters64,
    const ViceRipConfig& config,
    std::vector<EntityType>* outEntityTypes = nullptr,
    MapEntityLayer* outEntityLayer = nullptr,
    std::vector<ViceSpriteMeta>* outSpriteMeta = nullptr);

/**
 * @brief Rips a complete charset + screen map, arbitrary tile table, or 40x25 bitmap
 *        into `state` from parsed VICE snapshot buffers using arbitrary byte offsets.
 */
[[nodiscard]] Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const uint8_t* buffer64k,
    const uint8_t* colorRam1024,
    const uint8_t* vicRegisters64,
    const ViceRipConfig& config);

/** @brief Convenience overload ripping directly from an immutable `ViceSnapshot` (respecting `config.ramBank` and optional `overrides`). */
[[nodiscard]] Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const ViceSnapshot& snapshot,
    const ViceRipConfig& config,
    const VicePaletteOverrides& overrides = { });

/** @brief Serializes `recipe` to a schema v2 JSON object containing all 16 legacy preset keys plus v2 fields. */
[[nodiscard]] QJsonObject SerializeViceRipRecipe(const ViceRipRecipe& recipe);

/** @brief Serializes `recipe` to UTF-8 JSON bytes (compact for `Preferences`, indented for `.vchar64vice.json` files). */
[[nodiscard]] QByteArray SerializeViceRipRecipeJson(
    const ViceRipRecipe& recipe,
    bool compact = false);

/** @brief Deserializes a v1 (legacy/unversioned) or v2 JSON object into a validated, clamped `ViceRipRecipe`. */
[[nodiscard]] Result<ViceRipRecipe> DeserializeViceRipRecipe(const QJsonObject& obj);

/** @brief Parses UTF-8 JSON bytes and deserializes them via `DeserializeViceRipRecipe()`. */
[[nodiscard]] Result<ViceRipRecipe> DeserializeViceRipRecipeJson(const QByteArray& jsonBytes);

} // namespace vchar64::vice
