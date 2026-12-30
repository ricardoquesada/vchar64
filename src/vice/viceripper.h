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

#ifndef VCHAR64_VICE_VICERIPPER_H_
#define VCHAR64_VICE_VICERIPPER_H_

// Modular headless VICE snapshot asset rippers, configuration types, and
// versioned v1/v2 .vchar64vice.json recipe codec (vchar64_vice).
//
// Provides pure stage-level extraction functions (RipCharsetBytes,
// RipTilesetTable, RipCharMaterials, RipMapBuffers, RipPaletteAndColorTables)
// composed by both full-snapshot RipFromViceSnapshot() and incremental
// ViceRipSession.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <QByteArray>
#include <QJsonObject>
#include <QRect>
#include <QSize>

#include "core/result.h"
#include "state.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

// Tileset composition strategy used when ripping non-bitmap VICE snapshots.
enum class ViceTilesetMode : uint8_t {
    // Standard 1x1 character mode (TILE_LAYOUT_FORMULA, 1x1, interleaved = 1).
    kStandard1x1 = 0,
    // Formulaic multi-character tiles (Linear, Interleaved, or 2D Charset Sheet).
    kFormulaic = 1,
    // Explicit RAM or screen-extracted Arbitrary tile table (TILE_LAYOUT_ARBITRARY).
    kTileTable = 2,
};

// Byte layout of multi-character tile definitions inside C64 RAM.
enum class ViceTileLayout : uint8_t {
    // Contiguous W*H bytes per tile, row-major top-to-bottom.
    kInterleavedRowMajor = 0,
    // Contiguous W*H bytes per tile, row-major bottom-to-top (e.g. Rambo).
    kInterleavedRowMajorFlipY = 1,
    // Contiguous W*H bytes per tile, column-major left-to-right.
    kInterleavedColMajor = 2,
    // Planar lookup tables: numTiles bytes for (0,0), then (1,0), and so on.
    kPlanarRowMajor = 3,
};

// Memory layout of screen or level map cells inside C64 RAM.
enum class ViceMapLayout : uint8_t {
    // Standard row-major top-to-bottom (y * mapW + x).
    kRowMajor = 0,
    // Row-major bottom-to-top ((mapH - 1 - y) * mapW + x).
    kRowMajorFlipY = 1,
    // Column-major left-to-right (x * mapH + y, e.g. horizontal scrollers).
    kColumnMajor = 2,
};

// Parameters for ripping charsets, screen maps, tile tables, and 40x25 bitmaps
// from a parsed VICE 64 KiB snapshot bank at arbitrary byte offsets.
struct ViceRipConfig {
    // C128 RAM bank index (0..3, clamped to [0, snapshot.ramBankCount() - 1]).
    int ramBank = 0;
    // 16-bit C64 RAM base address for charset or 8 KiB bitmap data.
    uint16_t charsetOrBitmapAddress = 0x2000U;
    // 16-bit C64 RAM base address for Screen RAM.
    uint16_t screenRamAddress = 0x0400U;
    // Negative reads hardware $D800 Color RAM; 0..0xFFFF reads color bytes from
    // the 64 KiB RAM dump.
    int32_t colorRamAddress = -1;
    // State::CharacterMode enumerator value.
    uint8_t characterMode = 0U;
    // State::ForegroundColorMode enumerator value.
    uint8_t foregroundColorMode = 2U;
    // True rips a 40x25 Bitmap Hi-Res or Bitmap Multicolor screen.
    bool pictureRipMode = false;
    // Active non-bitmap tileset composition mode (1x1, Formulaic, or Tile Table).
    ViceTilesetMode tilesetMode = ViceTilesetMode::kStandard1x1;
    // Formulaic layout variant when tilesetMode == kFormulaic:
    // TILE_LAYOUT_FORMULA (Linear/Interleaved) or TILE_LAYOUT_FORMULA_SHEET (2D Sheet).
    State::TileLayoutMode formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
    // Formulaic stride when tilesetMode == kFormulaic:
    // 1 = Linear, 2..max = Interleaved, or sheet row stride (W..255, e.g. 16) for 2D Sheet.
    int tileInterleaved = 1;
    uint16_t tileTableAddress = 0x0000U;
    QSize tileSize { 1, 1 };
    // Number of tiles to rip in Arbitrary Tile Table mode (1..1,024).
    int tileCount = 64;
    ViceTileLayout tileLayout = ViceTileLayout::kInterleavedRowMajor;
    // Optional RAM address (0..0xFFFF) for One Per Tile (tileCount bytes) or
    // Per Char (Charset) (256 bytes) 4-bit colors.
    int32_t tileOrCharColorRamAddress = -1;
    // Optional RAM address (0..0xFFFF) for 256 4-bit character materials
    // (0..15).
    int32_t charMaterialsRamAddress = -1;
    // When true, reads (byte >> 4) & 0x0F from charMaterialsRamAddress.
    bool charMaterialsHighNibble = false;
    // Negative reads map cells from screenRamAddress; 0..0xFFFF reads map cells
    // independently from the 64 KiB RAM dump.
    int32_t mapRamAddress = -1;
    ViceMapLayout mapLayout = ViceMapLayout::kRowMajor;
    // When true, reads 2-byte little-endian map cell indices instead of 1-byte
    // indices.
    bool map16BitLE = false;
    QSize mapSize { 40, 25 };
    // Non-destructive tile-coordinate sub-region crop applied at finalize time.
    std::optional<QRect> mapCropRect;
    // Optional explicit row-major tile table (tileCount * tileW * tileH
    // entries) overriding RAM lookup when tilesetMode == kTileTable (for example,
    // tiles extracted directly from live Screen RAM).
    std::vector<uint16_t> customTileTableOverride;
    // Optional explicit map tile-ID buffer (mapSize.width() * mapSize.height()
    // entries) paired with customTileTableOverride.
    std::vector<uint16_t> customMapCellsOverride;
    // Optional explicit 4-bit color map paired with customMapCellsOverride.
    std::vector<uint8_t> customMapColorsOverride;

    [[nodiscard]] bool operator==(const ViceRipConfig&) const = default;
};

// Optional user or 6502-discovered VIC-II palette register overrides
// ($D021..$D024 and global foreground).
struct VicePaletteOverrides {
    // Optional override for $D021..$D024.
    std::optional<std::array<uint8_t, 4>> vicBgColors;
    // Optional override for global State::PEN_FOREGROUND (0..15).
    std::optional<uint8_t> globalForeground;

    [[nodiscard]] bool operator==(const VicePaletteOverrides&) const = default;
};

// Complete shareable VICE extraction recipe (Preferences presets and
// .vchar64vice.json files).
//
// Schema v2 preserves all 16 legacy v1 preset JSON keys as a strict superset so
// existing user presets load losslessly. In particular, JSON fgMode persists
// the legacy UI combo index (0=PER_CHAR, 1=PER_TILE, 2=GLOBAL, 3=PER_CHAR_DEF)
// rather than raw State::ForegroundColorMode values (where GLOBAL == 0 and
// PER_CHAR == 2), translating 0 <-> 2 via ForegroundModeForLegacyComboIndex()
// and LegacyComboIndexForForegroundMode().
struct ViceRipRecipe {
    static constexpr int kCurrentSchemaVersion = 2;

    ViceRipConfig config { };
    VicePaletteOverrides paletteOverrides { };

    [[nodiscard]] bool operator==(const ViceRipRecipe&) const = default;
};

// Output of RipTilesetTable() for incremental State::setTileTableDirect()
// updates.
struct RippedTilesetData {
    State::TileProperties tileProperties { };
    std::vector<uint16_t> tileTable;
};

// Output of RipMapBuffers() for incremental State::replaceActiveMapDirect()
// updates.
struct RippedMapData {
    QSize mapSize { 40, 25 };
    State::MapBuffer mapCells;
    State::ColorMapBuffer colorCells;
    State::ScreenColorMapBuffer screenColorCells;
};

// Output of RipPaletteAndColorTables() for incremental palette and color stage
// updates.
struct RippedPaletteData {
    // $D021..$D024 masked with & 0x0FU.
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U };
    State::TileColorsBuffer tileColors;
    State::TileScreenColorsBuffer tileScreenColors;
    std::optional<std::array<uint8_t, State::kLegacyTileColorsCount>> charColors;
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
};

// Returns a copy of rawVicRegisters with any active $D021..$D024 overrides
// applied (& 0x0FU).
[[nodiscard]] std::array<uint8_t, 64> ApplyPaletteOverridesToVicRegisters(
    const std::array<uint8_t, 64>& rawVicRegisters,
    const VicePaletteOverrides& overrides) noexcept;

// Returns the active global foreground pen (& 0x0FU), or
// State::TILE_COLORS_DEFAULT if unset.
[[nodiscard]] uint8_t EffectiveGlobalForeground(const VicePaletteOverrides& overrides) noexcept;

// Maps a legacy v1 JSON/UI fgMode combo index (0=PER_CHAR, 1=PER_TILE,
// 2=GLOBAL, 3=PER_CHAR_DEF) to State::ForegroundColorMode.
//
// Performs the 0 <-> 2 translation required because State::ForegroundColorMode
// enumerates GLOBAL = 0, PER_TILE = 1, PER_CHAR = 2, PER_CHAR_DEF = 3.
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

// Maps State::ForegroundColorMode back to the legacy v1 JSON/UI fgMode combo
// index (0..3), translating GLOBAL (0) -> 2 and PER_CHAR (2) -> 0.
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

// Returns the addressable character budget for Formulaic tiles in `characterMode`
// (64 in Extended Color Mode, 256 otherwise).
[[nodiscard]] constexpr int FormulaicCharBudget(uint8_t characterMode) noexcept
{
    return (characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR))
        ? State::ECM_CHAR_COUNT
        : 256;
}

// Returns the maximum valid Formulaic stride (or 2D Sheet row stride) for
// `(tileSize, characterMode, layoutMode)`.
[[nodiscard]] int FormulaicMaxInterleaved(
    QSize tileSize,
    uint8_t characterMode,
    State::TileLayoutMode layoutMode = State::TILE_LAYOUT_FORMULA) noexcept;

// Builds validated `State::TileProperties` for a `kFormulaic` `ViceRipConfig`.
[[nodiscard]] State::TileProperties BuildFormulaicTileProperties(
    const ViceRipConfig& config) noexcept;

// Returns the maximum addressable tile count for `config` (1,000 in Bitmap,
// `tileCount` in Tile Table, `State::formulaMaxTiles()` in Formulaic, or 256 in
// Standard 1x1).
[[nodiscard]] int EffectiveMaxTilesForConfig(const ViceRipConfig& config) noexcept;

// Returns true when config's charset or screen address requires unaligned RAM
// addressing.
[[nodiscard]] bool RecipeRequiresUnalignedAddresses(const ViceRipConfig& config) noexcept;

// Resolves the linear RAM cell index for visual map coordinate (x, y) under
// layout.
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

// Resolves the linear byte offset inside a RAM-backed tile table for
// sub-character `(subX, subY)` of `tileIndex` under `layout`.
[[nodiscard]] constexpr uint32_t ResolveViceTileTableOffset(
    int tileIndex,
    int subX,
    int subY,
    int tileWidth,
    int tileHeight,
    int tileCount,
    ViceTileLayout layout) noexcept
{
    const uint32_t tile_area = static_cast<uint32_t>(tileWidth) * static_cast<uint32_t>(tileHeight);
    switch (layout) {
    case ViceTileLayout::kInterleavedRowMajorFlipY:
        return static_cast<uint32_t>(tileIndex) * tile_area
            + static_cast<uint32_t>(tileHeight - 1 - subY) * static_cast<uint32_t>(tileWidth)
            + static_cast<uint32_t>(subX);
    case ViceTileLayout::kInterleavedColMajor:
        return static_cast<uint32_t>(tileIndex) * tile_area
            + static_cast<uint32_t>(subX) * static_cast<uint32_t>(tileHeight)
            + static_cast<uint32_t>(subY);
    case ViceTileLayout::kPlanarRowMajor:
        return (static_cast<uint32_t>(subY) * static_cast<uint32_t>(tileWidth)
                   + static_cast<uint32_t>(subX))
            * static_cast<uint32_t>(tileCount)
            + static_cast<uint32_t>(tileIndex);
    case ViceTileLayout::kInterleavedRowMajor:
    default:
        return static_cast<uint32_t>(tileIndex) * tile_area
            + static_cast<uint32_t>(subY) * static_cast<uint32_t>(tileWidth)
            + static_cast<uint32_t>(subX);
    }
}

// Extracts 2,048 charset bytes (Text/ECM) or 8,000 bitmap bytes
// (pictureRipMode) from ram64k.
[[nodiscard]] State::CharsetBuffer RipCharsetBytes(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

// Extracts TileProperties and _tileTable (1,000 Bitmap cells, Arbitrary tile
// table, 1x1 Standard, or multi-char Formulaic Linear/Interleaved/Sheet).
[[nodiscard]] RippedTilesetData RipTilesetTable(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

// Extracts 256 4-bit character materials from charMaterialsRamAddress (empty
// when < 0).
[[nodiscard]] std::vector<uint8_t> RipCharMaterials(
    const uint8_t* ram64k,
    const ViceRipConfig& config);

// Extracts map cells, $D800 color map, and Bitmap Screen RAM color map from
// ram64k and colorRam1024.
[[nodiscard]] RippedMapData RipMapBuffers(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const ViceRipConfig& config);

// Extracts $D021..$D024, tile colors (explicit RAM or reverse-guessed from
// mapCells/colorCells), Bitmap screen colors, and optional per-char colors.
[[nodiscard]] RippedPaletteData RipPaletteAndColorTables(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const uint8_t* vicRegisters64,
    const ViceRipConfig& config,
    const State::MapBuffer& mapCells,
    const State::ColorMapBuffer& colorCells);

// Rips a complete charset and screen map, arbitrary tile table, or 40x25 bitmap
// into state from parsed VICE snapshot buffers using arbitrary byte offsets.
[[nodiscard]] Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const uint8_t* buffer64k,
    const uint8_t* colorRam1024,
    const uint8_t* vicRegisters64,
    const ViceRipConfig& config);

// Convenience overload ripping directly from an immutable ViceSnapshot
// (respecting config.ramBank and optional overrides).
[[nodiscard]] Result<ImportReport> RipFromViceSnapshot(
    State& state,
    const ViceSnapshot& snapshot,
    const ViceRipConfig& config,
    const VicePaletteOverrides& overrides = { });

// Serializes recipe to a schema v2 JSON object containing all 16 legacy preset
// keys plus v2 fields.
[[nodiscard]] QJsonObject SerializeViceRipRecipe(const ViceRipRecipe& recipe);

// Serializes recipe to UTF-8 JSON bytes (compact for Preferences, indented for
// .vchar64vice.json files).
[[nodiscard]] QByteArray SerializeViceRipRecipeJson(
    const ViceRipRecipe& recipe,
    bool compact = false);

// Deserializes a v1 (legacy/unversioned) or v2 JSON object into a validated,
// clamped ViceRipRecipe.
[[nodiscard]] Result<ViceRipRecipe> DeserializeViceRipRecipe(const QJsonObject& obj);

// Parses UTF-8 JSON bytes and deserializes them via
// DeserializeViceRipRecipe().
[[nodiscard]] Result<ViceRipRecipe> DeserializeViceRipRecipeJson(const QByteArray& jsonBytes);

} // namespace vchar64::vice

#endif // VCHAR64_VICE_VICERIPPER_H_
