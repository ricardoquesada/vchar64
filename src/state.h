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
 * @file state.h
 * @brief Headless C64 / VIC-II document state model (`vchar64_core`).
 *
 * Encapsulates the coupled asset buffers of a VChar64 project across all five
 * VIC-II display modes (`Hi-Res`, `Multicolor`, `Extended Color`, `Bitmap Hi-Res`,
 * and `Bitmap Multicolor`):
 *
 * - **Charset (`_charset`):** `2,048`-byte (`256 x 8`) glyph RAM in Text modes
 *   (`64` active glyphs / `512` bytes in Extended Color Mode), expanding up to
 *   `32,768` bytes (`4,096 x 8` cells) in Bitmap modes.
 * - **Character, Tile & Screen Colors (`_tileColors`, `_tileScreenColors`,
 *   `_charColors`, `_charScreenColors`, `_colorMaps`, `_screenColorMaps`):**
 *   4-bit `$D800` Color RAM (`256..1,024` entries in Text/ECM, up to `4,096` in
 *   Bitmap; bit 3 gates Text Multicolor decoding while Bitmap Multicolor uses
 *   full 4-bit `0..15`) plus packed `(VmxHi << 4) | VmxLo` Screen RAM color
 *   planes for Bitmap modes, selectable globally, per tile, per map cell, or
 *   per character definition (`FOREGROUND_COLOR_PER_CHAR_DEF`).
 * - **Character & Tile Metadata (`_charMaterials`, `_tileTags`, `_tileNames`):**
 *   Lazy per-character 4-bit material/collision IDs (`0..15`), per-tile 8-bit
 *   tags (`0..255`), and sanitized per-tile ASCII names (`<= 32` chars).
 * - **Maps (`_maps`):** 1..255 shared-dimension (`1..4096 x 1..4096`) 16-bit
 *   tile-index grids.
 *
 * All interactive edits route through `QUndoCommand` friends onto `_undoStack`,
 * while binary importers and preview dialogs mutate validated state directly via
 * `*Direct`, `assignImportedBuffers()`, `replaceMap()`, and `replaceMaps()`.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QList>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QUndoStack>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "core/terrainset.h"

struct ClipboardPayload;

class PaintTileCommand;
class PasteCommand;
class CutCommand;
class FlipTileHCommand;
class FlipTileVCommand;
class ShiftDownTileCommand;
class ShiftUpTileCommand;
class ShiftLeftTileCommand;
class ShiftRightTileCommand;
class RotateTileCommand;
class InvertTileCommand;
class ClearTileCommand;
class SetTileCharCommand;
class AddTileCommand;
class DeleteTileCommand;
class DetachSharedTileCharsCommand;
class SetCharacterModeCommand;
class SetMulticolorModeCommand;
class SetTilePropertiesCommand;
class SetExportPropertiesCommand;
class SetMapSizeCommand;
class SetColorCommand;
class SetForegroundColorMode;
class ClearMapCommand;
class PaintMapCommand;
class FillMapCommand;
class AddMapCommand;
class DeleteMapCommand;
class MoveMapCommand;
class RenameMapCommand;
class PaintColorMapCommand;
class OptimizeAssetsCommand;
class SetFontKerningCommand;
class SetCharMaterialCommand;
class SetTileTagCommand;
class SetTileNameCommand;
class FloodFillTileCommand;
class ReflectTileHCommand;
class ReflectTileVCommand;
class SwapPensCommand;
class SwapCharsCommand;
class SwapTilesCommand;
class ModifyCharSlotCommand;
class PaintMapCellsCommand;
class TransformMapRegionCommand;
class CropMapCommand;
class SetMaterialPaletteCommand;
class SetTerrainSetsCommand;
class SetAnimationSetCommand;
class SetSpriteBankCommand;
class SetHardwarePlatformCommand;
class SetKeyMapConfigCommand;
class ReplaceCharsetCommand;
class ReplaceTilesetCommand;
class ReplaceCharMaterialsCommand;

namespace vchar64 {
struct AssetOptimizationOptions;
struct AssetOptimizationPlan;
struct AssetOptimizationStats;
} // namespace vchar64

/**
 * @brief Headless VIC-II / C64 character, tile, color, and map document model.
 *
 * Resides in `vchar64_core` (`Qt6::Core` + `Qt6::Gui` only, zero `Qt6::Widgets`
 * coupling) so all unit tests execute directly against the production `State`
 * and `QUndoStack` under `QTEST_GUILESS_MAIN`.
 */
class State : public QObject {
    Q_OBJECT

    // QUndoCommand subclasses invoke protected direct-mutation helpers so that
    // undo/redo transitions never recursively push new commands onto _undoStack.
    friend class PaintTileCommand;
    friend class PasteCommand;
    friend class CutCommand;
    friend class FlipTileHCommand;
    friend class FlipTileVCommand;
    friend class ShiftDownTileCommand;
    friend class ShiftUpTileCommand;
    friend class ShiftLeftTileCommand;
    friend class ShiftRightTileCommand;
    friend class RotateTileCommand;
    friend class InvertTileCommand;
    friend class ClearTileCommand;
    friend class SetTileCharCommand;
    friend class AddTileCommand;
    friend class DeleteTileCommand;
    friend class DetachSharedTileCharsCommand;
    friend class SetCharacterModeCommand;
    friend class SetMulticolorModeCommand;
    friend class SetTilePropertiesCommand;
    friend class SetExportPropertiesCommand;
    friend class SetMapSizeCommand;
    friend class SetColorCommand;
    friend class SetForegroundColorMode;
    friend class ClearMapCommand;
    friend class PaintMapCommand;
    friend class FillMapCommand;
    friend class FillMapRectCommand;
    friend class FillMapRectIncrementalCommand;
    friend class ModifyMapRowColCommand;
    friend class AddMapCommand;
    friend class DeleteMapCommand;
    friend class MoveMapCommand;
    friend class RenameMapCommand;
    friend class PaintColorMapCommand;
    friend class OptimizeAssetsCommand;
    friend class SetFontKerningCommand;
    friend class SetCharMaterialCommand;
    friend class SetTileTagCommand;
    friend class SetTileNameCommand;
    friend class FloodFillTileCommand;
    friend class ReflectTileHCommand;
    friend class ReflectTileVCommand;
    friend class SwapPensCommand;
    friend class SwapCharsCommand;
    friend class SwapTilesCommand;
    friend class ModifyCharSlotCommand;
    friend class PaintMapCellsCommand;
    friend class TransformMapRegionCommand;
    friend class CropMapCommand;
    friend class SetMaterialPaletteCommand;
    friend class SetTerrainSetsCommand;
    friend class SetActiveMapSizeCommand;
    friend class SetMapColorOverrideCommand;
    friend class SetFlexiGridCommand;
    friend class SetEntityTypesCommand;
    friend class SetMapEntityLayerCommand;
    friend class SetAnimationSetCommand;
    friend class SetSpriteBankCommand;
    friend class SetHardwarePlatformCommand;
    friend class SetKeyMapConfigCommand;
    friend class ReplaceCharsetCommand;
    friend class ReplaceTilesetCommand;
    friend class ReplaceCharMaterialsCommand;

public:
    /** @brief Size in bytes of one 256-glyph C64 character set (`256 * 8 = 2,048`). */
    static constexpr int CHAR_BUFFER_SIZE = 8 * 256;
    /** @brief Number of unique 8x8 glyphs addressable in VIC-II Extended Color Mode (`64`). */
    static constexpr int ECM_CHAR_COUNT = 64;
    /** @brief Size in bytes of an ECM 64-glyph character set (`64 * 8 = 512`). */
    static constexpr int ECM_CHAR_BUFFER_SIZE = 8 * ECM_CHAR_COUNT;
    /** @brief Maximum number of tiles supported in Arbitrary Composition mode for Text/ECM (`1,024`). */
    static constexpr int kMaxArbitraryTiles = 1024;
    /** @brief Maximum number of unique 8x8 cells supported in Bitmap modes (`4,096` = `32 KiB`). */
    static constexpr int kMaxBitmapChars = 4096;
    /** @brief Maximum number of tiles supported in Bitmap modes (`4,096`). */
    static constexpr int kMaxBitmapTiles = 4096;
    /** @brief Legacy 256-entry tile-color table length used by Formulaic exports and `.vchar64proj` v2–v4. */
    static constexpr int kLegacyTileColorsCount = 256;
    /** @brief Maximum number of per-tile Color RAM entries in Text/ECM (`1,024`). */
    static constexpr int TILE_COLORS_BUFFER_SIZE = kMaxArbitraryTiles;
    /** @brief Default 4-bit C64 foreground color index (`11` = Dark Grey, Multicolor bit 3 set). */
    static constexpr uint8_t TILE_COLORS_DEFAULT = 11U;
    /** @brief Default packed VIC-II Screen RAM byte (`(VmxHi << 4) | VmxLo`: white `1` on black `0`). */
    static constexpr uint8_t kDefaultScreenColor = 0x10U;

    /** @brief Maximum tile width in 8x8 characters (`32`). */
    static constexpr int MAX_TILE_WIDTH = 32;
    /** @brief Maximum tile height in 8x8 characters (`32`). */
    static constexpr int MAX_TILE_HEIGHT = 32;
    /** @brief Maximum sub-character area of a single tile (`32 * 32 = 1,024`). */
    static constexpr int kMaxTileArea = MAX_TILE_WIDTH * MAX_TILE_HEIGHT;
    /** @brief Maximum Formulaic character interleave stride (`255`, bounded by `VChar64Header::char_interleaved`). */
    static constexpr int kMaxInterleaved = 255;

    /** @brief Hard upper bound on map width or height (`4,096` cells) to prevent OOM allocations. */
    static constexpr int kMaxMapDim = 4096;
    /** @brief Maximum total cell count per single map (`4,096 * 4,096 = 16,777,216` bytes). */
    static constexpr size_t kMaxMapCells = 4096ULL * 4096ULL;
    /** @brief Maximum number of maps (levels/rooms) per project (`255`). */
    static constexpr int kMaxMaps = 255;
    /** @brief Maximum aggregate map cells across all maps (`64 MiB = 67,108,864` bytes). */
    static constexpr size_t kMaxTotalMapCells = 64ULL * 1024ULL * 1024ULL;
    /** @brief Maximum depth of `_undoStack` (`128` commands) to bound snapshot memory per document. */
    static constexpr int kDefaultUndoLimit = 128;
    /** @brief Maximum printable ASCII character length stored for a tile name (`32`). */
    static constexpr int kMaxTileNameLength = 32;
    /** @brief Maximum 4-bit character material / collision ID (`15`). */
    static constexpr uint8_t kMaxCharMaterial = 15U;

    using CharsetBuffer = std::vector<uint8_t>; /**< `charCount * 8` bytes (`2,048` in Text/ECM, up to `32,768` in Bitmap modes). */
    using TileColorsBuffer = std::vector<uint8_t>; /**< Per-tile 4-bit `$D800` Color RAM entries (`1,024` in Text/ECM, up to `4,096` in Bitmap modes). */
    using TileScreenColorsBuffer = std::vector<uint8_t>; /**< Per-tile packed VIC-II Screen RAM bytes `(VmxHi << 4) | VmxLo`. */
    using CharColorsBuffer = std::vector<uint8_t>; /**< Per-character 4-bit `$D800` Color RAM entries (`256` in Text/ECM, up to `4,096` in Bitmap modes). */
    using CharScreenColorsBuffer = std::vector<uint8_t>; /**< Per-character packed VIC-II Screen RAM bytes `(VmxHi << 4) | VmxLo` (empty in Text/ECM). */
    using MapBuffer = std::vector<uint16_t>; /**< 16-bit tile indices (`0..maxAllowedTiles() - 1`). */
    using ColorMapBuffer = std::vector<uint8_t>; /**< 4-bit C64 `$D800` Color RAM nibbles (`& 0x0FU`). */
    using ScreenColorMapBuffer = std::vector<uint8_t>; /**< Per-map-cell packed VIC-II Screen RAM bytes `(VmxHi << 4) | VmxLo`. */
    using CharGlyph = std::array<uint8_t, 8>;

    /** @brief Creates a zero-filled `CharsetBuffer` sized for `charCount` 8x8 cells (clamped to `1..kMaxBitmapChars`). */
    [[nodiscard]] static CharsetBuffer makeDefaultCharsetBuffer(int charCount = 256);
    /** @brief Creates a `TileColorsBuffer` filled with `TILE_COLORS_DEFAULT` (clamped to `1..kMaxBitmapTiles`). */
    [[nodiscard]] static TileColorsBuffer makeDefaultTileColorsBuffer(int tileCount = kMaxArbitraryTiles);
    /** @brief Creates a `TileScreenColorsBuffer` filled with `kDefaultScreenColor` (clamped to `1..kMaxBitmapTiles`). */
    [[nodiscard]] static TileScreenColorsBuffer makeDefaultTileScreenColorsBuffer(int tileCount = kMaxArbitraryTiles);
    /** @brief Creates a `CharColorsBuffer` filled with `TILE_COLORS_DEFAULT` (clamped to `1..kMaxBitmapChars`). */
    [[nodiscard]] static CharColorsBuffer makeDefaultCharColorsBuffer(int charCount = 256);
    /** @brief Creates a `CharScreenColorsBuffer` filled with `kDefaultScreenColor` (clamped to `1..kMaxBitmapChars`). */
    [[nodiscard]] static CharScreenColorsBuffer makeDefaultCharScreenColorsBuffer(int charCount = 256);
    /** @brief Sanitizes a tile name to at most `kMaxTileNameLength` printable ASCII characters (`0x20..0x7E`), trimmed. */
    [[nodiscard]] static QString sanitizeTileName(const QString& name);

    /**
     * @brief VIC-II character and bitmap display mode (`$D011` bits 5..6 / `$D016` bit 4).
     *
     * Prevents illegal hardware states (such as enabling both ECM and Multicolor
     * simultaneously) by representing all five valid VIC-II display modes cleanly.
     */
    enum CharacterMode {
        CHARACTER_MODE_HIRES = 0,
        CHARACTER_MODE_MULTICOLOR = 1,
        CHARACTER_MODE_EXTENDED_COLOR = 2,
        CHARACTER_MODE_BITMAP_HIRES = 3,
        CHARACTER_MODE_BITMAP_MULTICOLOR = 4,
    };
    Q_ENUM(CharacterMode)

    /**
     * @brief Logical VIC-II color pens mapped to `$D021`–`$D024` and `$D800` Color RAM.
     *
     * In Multicolor mode, 2-bit pixel pairs `00`, `01`, `10`, and `11` map to
     * `PEN_BACKGROUND`, `PEN_MULTICOLOR1`, `PEN_MULTICOLOR2`, and `PEN_FOREGROUND`
     * (low 3 bits `0..7` of Color RAM), respectively. In Extended Color Mode,
     * `$D021`–`$D024` serve as Background #0..#3 via `PEN_BG0`..`PEN_BG3`.
     */
    enum Pen {
        PEN_BACKGROUND = 0, /* $d021 (also ECM BG #0) */
        PEN_MULTICOLOR1 = 1, /* $d022 (also ECM BG #1) */
        PEN_MULTICOLOR2 = 2, /* $d023 (also ECM BG #2) */
        PEN_FOREGROUND = 3, /* color RAM: $d800-... */
        PEN_BACKGROUND3 = 4, /* $d024 (ECM BG #3) */

        PEN_MAX = 5,

        PEN_BG0 = PEN_BACKGROUND,
        PEN_BG1 = PEN_MULTICOLOR1,
        PEN_BG2 = PEN_MULTICOLOR2,
        PEN_BG3 = PEN_BACKGROUND3,
    };

    /** @brief Selects whether `PEN_FOREGROUND` reads a global register, per-tile Color RAM, per-cell Color RAM, or per-character Color RAM. */
    enum ForegroundColorMode {
        FOREGROUND_COLOR_GLOBAL = 0,
        FOREGROUND_COLOR_PER_TILE = 1,
        FOREGROUND_COLOR_PER_CHAR = 2, /**< One 4-bit C64 `$D800` Color RAM entry per map cell (`_colorMaps`). */
        FOREGROUND_COLOR_PER_CHAR_DEF = 3, /**< One 4-bit C64 `$D800` Color RAM entry per charset glyph (`_charColors`). */
    };

    /** @brief Selects whether tile sub-characters follow arithmetic progression or an explicit `_tileTable`. */
    enum TileLayoutMode : uint8_t {
        TILE_LAYOUT_FORMULA = 0, /**< Formulaic Linear (`interleaved == 1`) or Interleaved progression. */
        TILE_LAYOUT_ARBITRARY = 1, /**< Explicit `_tileTable[tile * W * H + y * W + x]` lookup (`1..1,024` tiles). */
    };
    Q_ENUM(TileLayoutMode)

    /** @brief Controls whether exported map tile indices use 8-bit or 16-bit little-endian cells. */
    enum class MapExportWidth : uint8_t {
        kAuto = 0, /**< Emits 16-bit LE when `maxTiles() > 256`, otherwise 8-bit bytes. */
        k8Bit = 1, /**< Forces 8-bit map cells (`& 0xFFU`). */
        k16Bit = 2, /**< Forces 16-bit little-endian words (`.word` in ASM, `uint16_t` in C). */
    };

    /** @brief Bitmask flags selecting which asset sections and options an export writes. */
    enum ExportFeature {
        EXPORT_FEATURE_NONE = 0,
        EXPORT_FEATURE_CHARSET = 1 << 0,
        EXPORT_FEATURE_MAP = 1 << 1,
        EXPORT_FEATURE_COLORS = 1 << 2,
        EXPORT_FEATURE_ECM_FULL_CHARSET = 1 << 3, /**< Export all 256 ECM chars instead of the active 64. */
        EXPORT_FEATURE_CURRENT_MAP_ONLY = 1 << 4, /**< Export only the active map instead of all project maps. */
        EXPORT_FEATURE_CHAR_COLORS = 1 << 5, /**< Export per-map `$D800` cell color planes (`_colorMaps`). */
        EXPORT_FEATURE_TILES = 1 << 6, /**< Export explicit tile-composition lookup table (`-tiles`). */
        EXPORT_FEATURE_SCREEN_COLORS = 1 << 7, /**< Export VIC-II Screen RAM color plane (`-screen-colors`). */
        EXPORT_FEATURE_KERNING = 1 << 8, /**< Export proportional glyph metrics and sparse kerning table (`-kerning`). */
        EXPORT_FEATURE_CHAR_MATERIALS = 1 << 9, /**< Export 4-bit per-character materials (`-materials`). */
        EXPORT_FEATURE_TILE_TAGS = 1 << 10, /**< Export 8-bit per-tile tags (`-tile-tags`). */
        EXPORT_FEATURE_ENTITIES = 1 << 11, /**< Export per-map 8-bit entities & trigger zones (`-entities`). */

        EXPORT_FEATURE_ALL = (EXPORT_FEATURE_CHARSET | EXPORT_FEATURE_MAP | EXPORT_FEATURE_COLORS),
        EXPORT_FEATURE_SELECTABLE_MASK = (EXPORT_FEATURE_ALL | EXPORT_FEATURE_CHAR_COLORS | EXPORT_FEATURE_TILES | EXPORT_FEATURE_SCREEN_COLORS | EXPORT_FEATURE_KERNING | EXPORT_FEATURE_CHAR_MATERIALS | EXPORT_FEATURE_TILE_TAGS), /**< User-selectable export sections (`0x07E7`). */
        EXPORT_FEATURE_V4_VALID_MASK = (EXPORT_FEATURE_ALL | EXPORT_FEATURE_ECM_FULL_CHARSET), /**< Legacy v4 export-feature mask. */
        EXPORT_FEATURE_V5_VALID_MASK = (EXPORT_FEATURE_V4_VALID_MASK | EXPORT_FEATURE_CURRENT_MAP_ONLY | EXPORT_FEATURE_CHAR_COLORS | EXPORT_FEATURE_TILES), /**< v5 export-feature mask (`0x7F`). */
        EXPORT_FEATURE_V6_VALID_MASK = (EXPORT_FEATURE_V5_VALID_MASK | EXPORT_FEATURE_SCREEN_COLORS), /**< 8-bit v6 header export-feature mask (`0xFF`). */
        EXPORT_FEATURE_VALID_MASK = (EXPORT_FEATURE_V6_VALID_MASK | EXPORT_FEATURE_KERNING | EXPORT_FEATURE_CHAR_MATERIALS | EXPORT_FEATURE_TILE_TAGS) /**< Alias for latest valid export-feature mask (`0x07FF`). */
    };

    /** @brief Target file encoding for binary and source-code asset exports. */
    enum ExportFormat : uint8_t {
        EXPORT_FORMAT_RAW = 0,
        EXPORT_FORMAT_PRG = 1,
        EXPORT_FORMAT_ASM = 2,
        EXPORT_FORMAT_C = 3,
    };

    /** @brief Screen-code keyboard layout used when typing characters into the map or charset views. */
    enum KeyboardMapping {
        KEYBOARD_MAPPING_C64 = 0, // Commodore 8-bit screen code (not PETSCII)
        KEYBOARD_MAPPING_ATARI8 = 1, // Atari 8-bit internal screen code
    };

    /**
     * @brief Multi-character tile dimensions (`1..32 x 1..32`), interleave stride, and layout mode.
     *
     * In `TILE_LAYOUT_FORMULA`, when `interleaved == 1`, a tile's `W * H` constituent
     * characters occupy contiguous indices `[tileIdx * W * H .. + W * H - 1]`; when
     * `interleaved > 1`, constituent characters step across charset banks by `interleaved`.
     * In `TILE_LAYOUT_ARBITRARY`, `interleaved` must be `1` and `tileCount` (`1..1,024`)
     * indexes `_tileTable`.
     */
    struct TileProperties {
        QSize size { 1, 1 };
        int interleaved = 1;
        TileLayoutMode layoutMode = TILE_LAYOUT_FORMULA;
        int tileCount = 0; /**< Active tile count in `TILE_LAYOUT_ARBITRARY` (`1..kMaxArbitraryTiles`); ignored in `FORMULA`. */

        [[nodiscard]] bool operator==(const TileProperties& other) const noexcept
        {
            if (size != other.size || interleaved != other.interleaved || layoutMode != other.layoutMode) {
                return false;
            }
            return (layoutMode == TILE_LAYOUT_FORMULA) || (tileCount == other.tileCount);
        }

        [[nodiscard]] bool operator!=(const TileProperties& other) const noexcept
        {
            return !(*this == other);
        }
    };

    /**
     * @brief Persisted export configuration (16-bit PRG load addresses, format, map width, and section mask).
     *
     * Uses explicit field-wise equality instead of `memcmp` so compiler-inserted struct
     * padding bytes never trigger undefined behavior or spurious undo entries.
     */
    struct ExportProperties {
        uint16_t addresses[8] { 0x3800U, 0x4000U, 0x4400U, 0x4800U, 0x4C00U, 0x5000U, 0x5400U, 0x5800U }; // 0: CHARSET, 1: MAP, 2: COLORS, 3: TILES, 4: SCREEN_COLORS, 5: KERNING, 6: CHAR_MATERIALS, 7: TILE_TAGS
        uint16_t entitiesAddress = 0x5C00U;
        ExportFormat format = EXPORT_FORMAT_RAW;
        uint16_t features = EXPORT_FEATURE_CHARSET;
        MapExportWidth mapWidth = MapExportWidth::kAuto;
        vchar64::AsmDialect asmDialect = vchar64::AsmDialect::k64tass;
        vchar64::MapExportOrder mapExportOrder = vchar64::MapExportOrder::kRowMajor;
        bool rleCompressMap = false;
        bool bundleSingleFile = false;
        vchar64::EntitySortOrder entitySortOrder = vchar64::EntitySortOrder::kNone;

        [[nodiscard]] bool hasExtendedExportOptions() const noexcept
        {
            return entitiesAddress != 0x5C00U
                || asmDialect != vchar64::AsmDialect::k64tass
                || mapExportOrder != vchar64::MapExportOrder::kRowMajor
                || rleCompressMap
                || bundleSingleFile
                || entitySortOrder != vchar64::EntitySortOrder::kNone
                || (features & EXPORT_FEATURE_ENTITIES) != 0U;
        }

        [[nodiscard]] bool operator==(const ExportProperties& other) const noexcept
        {
            return addresses[0] == other.addresses[0]
                && addresses[1] == other.addresses[1]
                && addresses[2] == other.addresses[2]
                && addresses[3] == other.addresses[3]
                && addresses[4] == other.addresses[4]
                && addresses[5] == other.addresses[5]
                && addresses[6] == other.addresses[6]
                && addresses[7] == other.addresses[7]
                && entitiesAddress == other.entitiesAddress
                && format == other.format
                && features == other.features
                && mapWidth == other.mapWidth
                && asmDialect == other.asmDialect
                && mapExportOrder == other.mapExportOrder
                && rleCompressMap == other.rleCompressMap
                && bundleSingleFile == other.bundleSingleFile
                && entitySortOrder == other.entitySortOrder;
        }

        [[nodiscard]] bool operator!=(const ExportProperties& other) const noexcept
        {
            return !(*this == other);
        }
    };

    /** @brief Optional per-map VIC-II `$D021`–`$D024` (and global FG) register override. */
    struct MapColorOverride {
        bool enabled = false;
        std::array<uint8_t, PEN_MAX> penColors { 1U, 5U, 7U, 11U, 6U };

        [[nodiscard]] bool operator==(const MapColorOverride& other) const noexcept
        {
            return enabled == other.enabled && penColors == other.penColors;
        }

        [[nodiscard]] bool operator!=(const MapColorOverride& other) const noexcept
        {
            return !(*this == other);
        }
    };

    /** @brief Flexi-Grid room slicing configuration for room overlays, room-sliced map export, and entity sorting. */
    struct FlexiGridConfig {
        bool enabled = false;
        QSize roomSize { 20, 12 };
        bool showRoomIndices = true;

        [[nodiscard]] bool isDefault() const noexcept
        {
            return !enabled && roomSize == QSize(20, 12) && showRoomIndices;
        }

        [[nodiscard]] bool operator==(const FlexiGridConfig& other) const noexcept
        {
            return enabled == other.enabled
                && roomSize == other.roomSize
                && showRoomIndices == other.showRoomIndices;
        }

        [[nodiscard]] bool operator!=(const FlexiGridConfig& other) const noexcept
        {
            return !(*this == other);
        }
    };

    /**
     * @brief Strided rectangular selection descriptor for Copy, Cut, and Paste operations.
     *
     * Encodes `count` rows of `blockSize` elements separated by `skip` elements in a source
     * grid of width `sourceRowWidth`, allowing rectangular 2D selections across the 16-column
     * charset grid, variable-width tileset grid, or `W x H` map grid.
     */
    struct CopyRange {
        enum BufferType {
            CHARS = 0,
            TILES = 1,
            MAP = 2
        };

        int offset = 0;
        int blockSize = 0;
        int skip = 0;
        int count = 0;
        int sourceRowWidth = 0;
        BufferType type = CHARS;
        TileProperties tileProperties { };
        int bufferSize = 0;
    };

    /** @brief Pre-computed 4-connected flood-fill target coordinates and tight bounding rectangle. */
    struct FloodFillPlan {
        QRect bounds;
        std::vector<QPoint> coords;
    };

    /**
     * @brief Pre-mutation snapshot of `_charset`, `_tileColors`, `_tileScreenColors`,
     *        `_charColors`, `_charScreenColors`, `_charMaterials`, and optional `_tileTable`.
     *
     * Used by `PasteCommand` and `CutCommand` to restore exact glyph, color,
     * character material, and arbitrary composition state atomically on `undo()`.
     */
    struct CharsetColorSnapshot {
        CharsetBuffer charset;
        TileColorsBuffer tileColors;
        TileScreenColorsBuffer tileScreenColors;
        CharColorsBuffer charColors;
        CharScreenColorsBuffer charScreenColors;
        std::vector<uint8_t> charMaterials;
        std::vector<uint16_t> tileTable;
    };

    /** @brief Per-slot glyph and metadata update applied by `DetachSharedTileCharsCommand`. */
    struct DetachSlotUpdate {
        uint16_t physicalChar = 0U;
        uint16_t logicalChar = 0U;
        CharGlyph glyph { };
        uint8_t charColor = TILE_COLORS_DEFAULT;
        uint8_t charScreenColor = kDefaultScreenColor;
        uint8_t charMaterial = 0U;
    };

    /**
     * @brief Bounded rectangular map snapshot used by map undo commands.
     *
     * Stores the original 16-bit tile indices and optional per-cell `$D800` / Screen RAM
     * colors inside `bounds` (`width * height` elements each, or empty color vectors on
     * tile-only patches) prior to mutation so `undo()` restores interior untouched
     * cells cleanly.
     */
    struct MapRegionPatch {
        QRect bounds;
        MapBuffer cells;
        ColorMapBuffer colorCells;
        ScreenColorMapBuffer screenColorCells;
    };

    /**
     * @brief Sparse pre-stroke map cell snapshot used by `PaintMapCommand`.
     *
     * Records a single map cell's original tile index, `$D800` color nibble, and
     * Screen RAM color byte keyed by `linearIndex` so long diagonal brush drags stay
     * O(1) per step and O(N) in memory instead of allocating dense bounding rectangles.
     */
    struct SparseMapCell {
        uint32_t linearIndex = 0U;
        uint16_t tile = 0U;
        uint8_t color = TILE_COLORS_DEFAULT;
        uint8_t screenColor = kDefaultScreenColor;
    };

    /** @brief Single cell write specification for batch map painting (`PaintMapCellsCommand`). */
    struct MapCellEdit {
        QPoint coord;
        uint16_t tile = 0U;
        bool applyColor = false;
        uint8_t color = TILE_COLORS_DEFAULT;
        bool applyScreenColor = false;
        uint8_t screenColor = kDefaultScreenColor;
    };

    /** @brief Region transform operation supported by `TransformMapRegionCommand`. */
    enum class MapRegionTransform : uint8_t {
        kFlipH = 0,
        kFlipV = 1,
        kScrollLeft = 2,
        kScrollRight = 3,
        kScrollUp = 4,
        kScrollDown = 5,
    };

    /** @brief Atomic pre-/post-operation snapshot for reference-corrected char/tile swap and slot edits. */
    struct FullAssetSnapshot {
        CharsetBuffer charset;
        TileColorsBuffer tileColors;
        TileScreenColorsBuffer tileScreenColors;
        CharColorsBuffer charColors;
        CharScreenColorsBuffer charScreenColors;
        std::vector<uint8_t> charMaterials;
        std::vector<uint8_t> tileTags;
        std::vector<QString> tileNames;
        std::vector<uint16_t> tileTable;
        std::vector<MapBuffer> maps;
        vchar64::FontKerningTable fontKerning;
        std::vector<vchar64::TerrainSet> terrainSets;
        int charIndex = 0;
        int tileIndex = 0;
    };

    /**
     * @brief Lossless snapshot of tileset composition, tile/char foreground colors,
     *        map cell references, and per-tile metadata for `ReplaceTilesetCommand`.
     */
    struct TilesetSnapshot {
        TileProperties tileProperties { };
        std::vector<uint16_t> tileTable;
        TileColorsBuffer tileColors;
        CharColorsBuffer charColors;
        ForegroundColorMode foregroundColorMode = FOREGROUND_COLOR_GLOBAL;
        std::vector<MapBuffer> maps;
        std::vector<uint8_t> tileTags;
        std::vector<QString> tileNames;
        vchar64::FontKerningTable fontKerning;
        int tileIndex = 0;
    };

    /**
     * @brief Atomic pre-/post-optimization snapshot used by `OptimizeAssetsCommand`.
     *
     * Captures `_charset`, `_tileColors`, `_tileScreenColors`, `_charColors`,
     * `_charScreenColors`, `_charMaterials`, `_tileTags`, `_tileNames`,
     * `_tileProperties`, `_tileTable`, `_maps`, `_fontKerning`, and cursor indices
     * so optimization and `undo()`/`redo()` replay deterministically.
     */
    struct AssetOptimizationSnapshot {
        CharsetBuffer charset;
        TileColorsBuffer tileColors;
        TileScreenColorsBuffer tileScreenColors;
        CharColorsBuffer charColors;
        CharScreenColorsBuffer charScreenColors;
        std::vector<uint8_t> charMaterials;
        std::vector<uint8_t> tileTags;
        std::vector<QString> tileNames;
        TileProperties tileProperties { };
        std::vector<uint16_t> tileTable;
        std::vector<MapBuffer> maps;
        vchar64::FontKerningTable fontKerning;
        int charIndex = 0;
        int tileIndex = 0;
    };

    State(const QString& filename, const QSize& mapSize);
    explicit State(const QString& filename);
    State();
    ~State() override;

    /** @brief Deep-copies document buffers and properties from `state` and clears `_undoStack`. */
    void copyState(const State& state);
    /** @brief Resets the document to the default C64 Upper/Graphics ROM charset and `40x25` map. */
    void reset();

    /** @brief Auto-detects format by extension (`.vchar64proj`, `.ctm`, `.prg`/`.64c`, or raw) and loads `filename`. */
    vchar64::Result<vchar64::ImportReport> openFile(const QString& filename);
    /** @brief Atomically writes a v5/v6 `.vchar64proj` project file (1..255 maps, all 5 VIC-II Text/ECM/Bitmap modes) to `filename` and marks `_undoStack` clean. */
    vchar64::Result<void> saveProject(const QString& filename);
    /** @brief Exports selected sections (`CHARSET`, `MAP`, `COLORS`, `CHAR_COLORS`, `TILES`, `SCREEN_COLORS`) as raw headerless binary files. */
    vchar64::Result<void> exportRaw(const QString& filename, const ExportProperties& properties);
    /** @brief Exports selected sections as 2-byte little-endian load-address `.prg` files. */
    vchar64::Result<void> exportPRG(const QString& filename, const ExportProperties& properties);
    /** @brief Exports selected sections as 6502 assembly `.byte` tables. */
    vchar64::Result<void> exportAsm(const QString& filename, const ExportProperties& properties);
    /** @brief Exports selected sections into a single ISO C17 `.c` source file (`const uint8_t <id>[<N>]`). */
    vchar64::Result<void> exportC(const QString& filename, const ExportProperties& properties);
    /**
     * @brief Renders and atomically saves the tileset and/or map(s) as PNG image(s).
     *
     * When `exportAllMaps` is `true` and multiple maps exist, writes one `-mapNN.png`
     * file per map; otherwise writes a single `-map.png` for the active map.
     */
    vchar64::Result<void> exportPNG(
        const QString& filename,
        bool exportTileset = true,
        bool exportMap = true,
        bool transparentBackground = true,
        bool exportAllMaps = true);
    /** @brief Re-runs the most recent export using `_exportedFilename` and `_exportProperties`. */
    vchar64::Result<void> export_();
    /**
     * @brief Returns the charset byte count for binary/source export under `properties`.
     *
     * Emits `512` bytes (`64` active ECM glyphs) in Extended Color Mode unless
     * `EXPORT_FEATURE_ECM_FULL_CHARSET` is set (for split-screen programs using
     * glyphs `64..255` in another mode), `activeCharCount() * 8` bytes in Bitmap
     * modes (up to `32,768` bytes), and `2,048` bytes in Text modes.
     */
    [[nodiscard]] size_t exportCharsetByteCount(const ExportProperties& properties) const noexcept
    {
        if (!isExtendedColorMode() || (properties.features & EXPORT_FEATURE_ECM_FULL_CHARSET) != 0U) {
            return _charset.size();
        }
        return static_cast<size_t>(ECM_CHAR_BUFFER_SIZE);
    }
    /** @brief Returns the charset byte count for binary/source export under `_exportProperties`. */
    [[nodiscard]] size_t exportCharsetByteCount() const noexcept
    {
        return exportCharsetByteCount(_exportProperties);
    }
    /** @brief Returns the tile-colors byte count (`maxTiles()` in `Arbitrary`, `max(256, maxTiles())` in `Formulaic`). */
    [[nodiscard]] size_t exportTileColorsByteCount() const noexcept
    {
        if (isArbitraryTileLayout()) {
            return static_cast<size_t>(maxTiles());
        }
        return static_cast<size_t>(std::max(kLegacyTileColorsCount, maxTiles()));
    }
    /** @brief Returns the exported `-tiles` table byte count (`1` byte/entry for `<= 256` chars, `2` bytes/entry in Bitmap `> 256` chars). */
    [[nodiscard]] size_t exportTilesByteCount() const noexcept;
    /** @brief Returns the exported `-screen-colors` byte count (`0` in non-Bitmap modes, else map/tile/char screen-color plane size). */
    [[nodiscard]] size_t exportScreenColorsByteCount() const noexcept;
    /** @brief Returns the exact serialized `-kerning` binary payload byte count (`0` when disabled or empty). */
    [[nodiscard]] size_t exportKerningByteCount() const;

    /** @brief Inserts `-charset`, `-map`, `-colors`, `-char-colors`, `-tiles`, `-screen-colors`, `-kerning`, `-materials`, or `-tile-tags` before the file extension when exporting multi-file formats. */
    [[nodiscard]] static QString filenameFixSuffix(const QString& filename, ExportFeature suffix);
    /** @brief Inserts `-map` / `-char-colors` / `-screen-colors` (when `mapCount <= 1`) or zero-padded `01`..`255` variants before the file extension. */
    [[nodiscard]] static QString mapFilenameFixSuffix(
        const QString& filename,
        int mapIndex,
        int mapCount,
        ExportFeature suffix = EXPORT_FEATURE_MAP);
    /** @brief Strips any trailing VChar64 export feature suffix (including numbered map suffixes such as `-map01`, `-char-colors02`, or `-screen-colors03`) from `baseName`. */
    [[nodiscard]] static QString stripExportSuffix(QString baseName);

    /**
     * @brief Resolves the C64 color index (`0..15`, or `0..7` for Text Multicolor `PEN_FOREGROUND`) for `pen` on `tileIdx`.
     *
     * When `pen == PEN_FOREGROUND` and Text Multicolor (`CHARACTER_MODE_MULTICOLOR`) decoding is
     * active for `tileIdx`, masks out bit 3 (`& 0x07`) to match VIC-II hardware Color RAM behavior.
     * Bitmap Multicolor (`CHARACTER_MODE_BITMAP_MULTICOLOR`) retains all 4 bits (`0..15`).
     */
    [[nodiscard]] int getColorForPen(int pen, int tileIdx) const;
    [[nodiscard]] int getColorForPen(int pen) const;
    [[nodiscard]] int getColorForPenForChar(int pen, int charIndex) const;
    [[nodiscard]] int getGlobalColorForPen(int pen) const noexcept;
    void setColorForPen(int pen, int color, int tileIdx);
    void setColorForPen(int pen, int color);
    void setColorForPenForChar(int pen, int color, int charIndex);

    void setSelectedPen(int pen);
    [[nodiscard]] int getSelectedPen() const noexcept { return _selectedPen; }

    /** @brief Maps an ECM 2-bit background bank (`0..3`) to the corresponding `State::Pen` (`$D021`–`$D024`). */
    [[nodiscard]] static constexpr int penForExtendedBgBank(int bank) noexcept
    {
        switch (static_cast<unsigned int>(bank) & 0x03U) {
        case 1U:
            return PEN_MULTICOLOR1;
        case 2U:
            return PEN_MULTICOLOR2;
        case 3U:
            return PEN_BACKGROUND3;
        default:
            return PEN_BACKGROUND;
        }
    }
    /** @brief Returns true if `pen` paints background pixels in the active display mode. */
    [[nodiscard]] bool isBackgroundPen(int pen) const noexcept;
    /** @brief Resolves the background C64 color (`0..15`) for screen code `charIndex`. */
    [[nodiscard]] int getBackgroundColorForChar(int charIndex) const noexcept;

    /** @brief Pushes an undoable command switching the VIC-II display mode (`Hi-Res`, `Multicolor`, `Extended Color`, `Bitmap Hi-Res`, or `Bitmap Multicolor`). */
    void setCharacterMode(CharacterMode mode);
    /** @brief Returns the active VIC-II character/bitmap display mode. */
    [[nodiscard]] CharacterMode characterMode() const noexcept { return _characterMode; }
    /** @brief Returns `true` when Extended Color Mode (`$D011` bit 6) is active. */
    [[nodiscard]] bool isExtendedColorMode() const noexcept { return _characterMode == CHARACTER_MODE_EXTENDED_COLOR; }
    /** @brief Compatibility wrapper pushing an undoable switch between Multicolor (`$D016` bit 4) and Hi-Res mode. */
    void setMulticolorMode(bool enabled);
    /** @brief Returns `true` strictly when Text Multicolor mode (`CHARACTER_MODE_MULTICOLOR`) is active. */
    [[nodiscard]] bool isMulticolorMode() const noexcept { return _characterMode == CHARACTER_MODE_MULTICOLOR; }
    /** @brief Returns `true` when `mode` is a VIC-II Bitmap mode (`CHARACTER_MODE_BITMAP_HIRES` or `CHARACTER_MODE_BITMAP_MULTICOLOR`). */
    [[nodiscard]] static constexpr bool isBitmapMode(CharacterMode mode) noexcept
    {
        return mode == CHARACTER_MODE_BITMAP_HIRES || mode == CHARACTER_MODE_BITMAP_MULTICOLOR;
    }
    /** @brief Returns `true` when either VIC-II Bitmap mode is active. */
    [[nodiscard]] bool isBitmapMode() const noexcept { return isBitmapMode(_characterMode); }
    /** @brief Returns `true` when Bitmap Hi-Res (`CHARACTER_MODE_BITMAP_HIRES`) is active. */
    [[nodiscard]] bool isBitmapHiResMode() const noexcept { return _characterMode == CHARACTER_MODE_BITMAP_HIRES; }
    /** @brief Returns `true` when Bitmap Multicolor (`CHARACTER_MODE_BITMAP_MULTICOLOR`) is active. */
    [[nodiscard]] bool isBitmapMulticolorMode() const noexcept { return _characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR; }
    /** @brief Returns `true` when any 2bpp Multicolor mode (`CHARACTER_MODE_MULTICOLOR` or `CHARACTER_MODE_BITMAP_MULTICOLOR`) is active. */
    [[nodiscard]] bool isAnyMulticolorMode() const noexcept
    {
        return _characterMode == CHARACTER_MODE_MULTICOLOR || _characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR;
    }
    /** @brief Returns the maximum addressable 8x8 cell capacity for `mode` (`256` for Text/ECM, `kMaxBitmapChars` for Bitmap). */
    [[nodiscard]] static constexpr int maxChars(CharacterMode mode) noexcept
    {
        return isBitmapMode(mode) ? kMaxBitmapChars : 256;
    }
    /** @brief Returns the maximum addressable 8x8 cell capacity for the active display mode. */
    [[nodiscard]] int maxChars() const noexcept { return maxChars(_characterMode); }
    /** @brief Returns the number of active 8x8 cells currently backed by `_charset` (`256` in Text/ECM, `1..kMaxBitmapChars` in Bitmap). */
    [[nodiscard]] int activeCharCount() const noexcept;
    /** @brief Returns the maximum allowed tile count for `mode` (`kMaxArbitraryTiles` for Text/ECM, `kMaxBitmapTiles` for Bitmap). */
    [[nodiscard]] static constexpr int maxAllowedTiles(CharacterMode mode) noexcept
    {
        return isBitmapMode(mode) ? kMaxBitmapTiles : kMaxArbitraryTiles;
    }
    /** @brief Returns the maximum allowed tile count for the active display mode. */
    [[nodiscard]] int maxAllowedTiles() const noexcept { return maxAllowedTiles(_characterMode); }

    /** @brief Returns the packed Screen RAM color byte `(VmxHi << 4) | VmxLo` for `tileIdx` (`kDefaultScreenColor` if out of range). */
    [[nodiscard]] uint8_t getScreenColorForTile(int tileIdx) const noexcept;
    /** @brief Returns the packed Screen RAM color byte `(VmxHi << 4) | VmxLo` for `charIndex` (`kDefaultScreenColor` if empty or out of range). */
    [[nodiscard]] uint8_t getScreenColorForChar(int charIndex) const noexcept;
    /** @brief Returns the packed Screen RAM color byte `(VmxHi << 4) | VmxLo` at `mapCoord` in `mapIndex` (`kDefaultScreenColor` if unavailable). */
    [[nodiscard]] int getScreenColorFromMap(int mapIndex, const QPoint& mapCoord) const;
    /** @brief Returns the packed Screen RAM color byte `(VmxHi << 4) | VmxLo` at `mapCoord` in the active map. */
    [[nodiscard]] int getScreenColorFromMap(const QPoint& mapCoord) const;

    void setForegroundColorMode(ForegroundColorMode mode);
    [[nodiscard]] ForegroundColorMode getForegroundColorMode() const noexcept { return _foregroundColorMode; }

    /**
     * @brief Checks whether `tileIdx` decodes as `4x8` 2bpp VIC-II Multicolor (`CHARACTER_MODE_MULTICOLOR` AND foreground color `>= 8`).
     *
     * On the MOS 6567/6569 VIC-II, enabling `$D016` bit 4 (`CHARACTER_MODE_MULTICOLOR`) puts
     * characters with Color RAM bit 3 cleared (`0..7`) into standard `8x8` Hi-Res mode and
     * only decodes characters with Color RAM bit 3 set (`8..15`) as `4x8` 2-bit pixel pairs.
     * Always returns `false` in `CHARACTER_MODE_HIRES` and `CHARACTER_MODE_EXTENDED_COLOR`.
     */
    [[nodiscard]] bool shouldBeDisplayedInMulticolor2(int tileIdx) const noexcept;
    /** @brief Checks whether character `charIndex` decodes as `4x8` 2bpp VIC-II Multicolor. */
    [[nodiscard]] bool shouldBeDisplayedInMulticolorForChar(int charIndex) const noexcept;

    [[nodiscard]] QString getLoadedFilename() const { return _loadedFilename; }
    [[nodiscard]] QString getSavedFilename() const { return _savedFilename; }
    [[nodiscard]] QString getExportedFilename() const { return _exportedFilename; }
    void setLoadedFilenameDirect(const QString& filename) { _loadedFilename = filename; }
    void setExportedFilenameDirect(const QString& filename) { _exportedFilename = filename; }

    void setTileProperties(const TileProperties& properties);
    [[nodiscard]] TileProperties getTileProperties() const noexcept { return _tileProperties; }
    [[nodiscard]] TileProperties tileProperties() const noexcept { return _tileProperties; }

    void setExportProperties(const ExportProperties& properties);
    [[nodiscard]] ExportProperties getExportProperties() const noexcept { return _exportProperties; }
    [[nodiscard]] ExportProperties exportProperties() const noexcept { return _exportProperties; }

    /** @brief Returns the document's proportional glyph spacing and sparse kerning table. */
    [[nodiscard]] const vchar64::FontKerningTable& fontKerning() const noexcept { return _fontKerning; }
    /** @brief Returns `true` when the document holds an active `FontKerningTable`. */
    [[nodiscard]] bool hasFontKerning() const noexcept { return !_fontKerning.isEmpty(); }
    /** @brief Pushes an undoable `SetFontKerningCommand` if the normalized table differs from `_fontKerning`. */
    void setFontKerning(const vchar64::FontKerningTable& kerning);

    void setMapSize(const QSize& mapSize);
    [[nodiscard]] const QSize& getMapSize() const noexcept { return _mapSize; }
    [[nodiscard]] const QSize& mapSize() const noexcept { return _mapSize; }
    /** @brief Returns the dimensions of map `mapIndex` (active map when `-1`). */
    [[nodiscard]] QSize getMapSize(int mapIndex) const noexcept;
    /** @brief Returns all per-map dimensions parallel to `maps()`. */
    [[nodiscard]] const std::vector<QSize>& mapSizes() const noexcept { return _mapSizes; }
    /** @brief Returns `true` when every project map shares identical dimensions. */
    [[nodiscard]] bool hasUniformMapSizes() const noexcept;
    /** @brief Returns `true` if resizing ONLY the active map to `mapSize` fits within `kMaxTotalMapCells`. */
    [[nodiscard]] bool canResizeActiveMapTo(const QSize& mapSize) const noexcept;
    /** @brief Resizes ONLY the active map (and its color planes) to `mapSize` (undoable). */
    void setActiveMapSize(const QSize& mapSize);
    /** @brief Returns the optional per-map `$D021`–`$D024` color override for `mapIndex` (active map when `-1`). */
    [[nodiscard]] const MapColorOverride& mapColorOverride(int mapIndex = -1) const noexcept;
    /** @brief Returns all per-map `$D021`–`$D024` overrides parallel to `maps()`. */
    [[nodiscard]] const std::vector<MapColorOverride>& mapColorOverrides() const noexcept { return _mapColorOverrides; }
    /** @brief Returns `true` when any map has an active `$D021`–`$D024` color override. */
    [[nodiscard]] bool hasMapColorOverrides() const noexcept;
    /** @brief Pushes an undoable command updating map `mapIndex`'s `$D021`–`$D024` override. */
    void setMapColorOverride(int mapIndex, const MapColorOverride& overrideConfig);
    /** @brief Directly sets map `mapIndex`'s color override without undo or signals (for importers/tests). */
    void setMapColorOverrideDirect(int mapIndex, const MapColorOverride& overrideConfig);
    /** @brief Returns the Flexi-Grid room slicing configuration. */
    [[nodiscard]] const FlexiGridConfig& flexiGrid() const noexcept { return _flexiGrid; }
    /** @brief Returns `true` when the Flexi-Grid configuration differs from defaults. */
    [[nodiscard]] bool hasCustomFlexiGrid() const noexcept { return !_flexiGrid.isDefault(); }
    /** @brief Pushes an undoable command updating the Flexi-Grid room configuration. */
    void setFlexiGrid(const FlexiGridConfig& config);
    /** @brief Directly sets `_flexiGrid` without undo or signals (for importers/tests). */
    void setFlexiGridDirect(const FlexiGridConfig& config) noexcept;
    /** @brief Returns all user-defined 8-bit Entity Types (`0..255`). */
    [[nodiscard]] const std::vector<vchar64::EntityType>& entityTypes() const noexcept { return _entityTypes; }
    /** @brief Finds an `EntityType` by `typeId`, or returns `nullptr` if undefined. */
    [[nodiscard]] const vchar64::EntityType* findEntityType(uint8_t typeId) const noexcept;
    /** @brief Returns the entity/trigger layer for `mapIndex` (active map when `-1`). */
    [[nodiscard]] const vchar64::MapEntityLayer& entityLayer(int mapIndex = -1) const noexcept;
    /** @brief Returns all per-map entity layers parallel to `maps()`. */
    [[nodiscard]] const std::vector<vchar64::MapEntityLayer>& entityLayers() const noexcept { return _mapEntityLayers; }
    /** @brief Returns `true` when any entity type, placed entity, or trigger zone is defined. */
    [[nodiscard]] bool hasEntityData() const noexcept;
    /** @brief Pushes an undoable command replacing `_entityTypes`. */
    void setEntityTypes(const std::vector<vchar64::EntityType>& types);
    /** @brief Pushes an undoable command replacing map `mapIndex`'s entity/trigger layer. */
    void setMapEntityLayer(
        int mapIndex,
        const vchar64::MapEntityLayer& layer,
        const QString& undoText = { });
    /** @brief Directly replaces entity types and per-map layers without undo/signals (for importers/tests). */
    void setEntityDataDirect(
        std::vector<vchar64::EntityType> types,
        std::vector<vchar64::MapEntityLayer> layers);
    /** @brief Returns the project's C64 background animation set (tile sequences + charset pixel cycles). */
    [[nodiscard]] const vchar64::AnimationSet& animationSet() const noexcept { return _animationSet; }
    /** @brief Returns `true` when any tile or charset cycle animation is defined. */
    [[nodiscard]] bool hasAnimations() const noexcept { return !_animationSet.isEmpty(); }
    /** @brief Pushes an undoable command replacing `_animationSet`. */
    void setAnimationSet(const vchar64::AnimationSet& animSet);
    /** @brief Directly replaces `_animationSet` without undo or signals (for importers/tests). */
    void setAnimationSetDirect(const vchar64::AnimationSet& animSet);
    /** @brief Returns the project's 64-byte aligned C64 hardware sprite bank and sprite animations. */
    [[nodiscard]] const vchar64::SpriteBank& spriteBank() const noexcept { return _spriteBank; }
    /** @brief Returns `true` when any hardware sprite or sprite animation is defined. */
    [[nodiscard]] bool hasSprites() const noexcept { return !_spriteBank.isEmpty(); }
    /** @brief Pushes an undoable command replacing `_spriteBank`. */
    void setSpriteBank(const vchar64::SpriteBank& bank);
    /** @brief Directly replaces `_spriteBank` without undo or signals (for importers/tests). */
    void setSpriteBankDirect(const vchar64::SpriteBank& bank);
    /** @brief Returns the active retro target hardware profile (`kC64VicII` default). */
    [[nodiscard]] vchar64::HardwarePlatform hardwarePlatform() const noexcept { return _hardwarePlatform; }
    /** @brief Returns the full immutable `HardwareProfile` descriptor for `hardwarePlatform()`. */
    [[nodiscard]] const vchar64::HardwareProfile& hardwareProfile() const noexcept
    {
        return vchar64::GetHardwareProfile(_hardwarePlatform);
    }
    /** @brief Returns `true` when a non-C64 target hardware profile is selected. */
    [[nodiscard]] bool hasCustomHardwareProfile() const noexcept
    {
        return _hardwarePlatform != vchar64::HardwarePlatform::kC64VicII;
    }
    /** @brief Pushes an undoable command switching `_hardwarePlatform`. */
    void setHardwarePlatform(vchar64::HardwarePlatform platform);
    /** @brief Directly sets `_hardwarePlatform` without undo or signals (for importers/tests). */
    void setHardwarePlatformDirect(vchar64::HardwarePlatform platform) noexcept { _hardwarePlatform = platform; }
    /** @brief Returns the expanded Text Mode key map configuration. */
    [[nodiscard]] const vchar64::KeyMapConfig& keyMapConfig() const noexcept { return _keyMapConfig; }
    /** @brief Returns `true` when a non-default Text Mode key map is configured. */
    [[nodiscard]] bool hasCustomKeyMap() const noexcept { return !_keyMapConfig.isDefault(); }
    /** @brief Pushes an undoable command replacing `_keyMapConfig`. */
    void setKeyMapConfig(const vchar64::KeyMapConfig& config);
    /** @brief Directly sets `_keyMapConfig` without undo or signals (for importers/tests). */
    void setKeyMapConfigDirect(const vchar64::KeyMapConfig& config);
    /** @brief Returns the raw project-level (non-overridden) pen color for `pen` (`0..4`). */
    [[nodiscard]] uint8_t basePenColor(int pen) const noexcept;
    /** @brief Returns true if adding another map of `mapSize` (active map size when default) respects `kMaxMaps`, `kMaxMapDim`, `kMaxMapCells`, and `kMaxTotalMapCells` summed across heterogeneous `_mapSizes`. */
    [[nodiscard]] bool canAddMap(const QSize& mapSize = QSize()) const noexcept;
    /** @brief Returns true if resizing all maps to `mapSize` respects `kMaxMapDim`, `kMaxMapCells`, and `kMaxTotalMapCells`. */
    [[nodiscard]] bool canResizeMapsTo(const QSize& mapSize) const noexcept;

    [[nodiscard]] bool isValidMapCoord(const QPoint& pt) const noexcept;
    /** @brief Returns the clamped tile index at `mapCoord` in `mapIndex` (`0` if out of bounds). */
    [[nodiscard]] int getTileIndexFromMap(int mapIndex, const QPoint& mapCoord) const;
    /** @brief Returns the clamped tile index at `mapCoord` in the active map (`0` if out of bounds). */
    [[nodiscard]] int getTileIndexFromMap(const QPoint& mapCoord) const;
    /** @brief Returns the 4-bit C64 `$D800` color at `mapCoord` in `mapIndex` (`TILE_COLORS_DEFAULT` if `mapIndex` or `mapCoord` is out of bounds). */
    [[nodiscard]] int getColorFromMap(int mapIndex, const QPoint& mapCoord) const;
    /** @brief Returns the 4-bit C64 `$D800` color at `mapCoord` in the active map (`TILE_COLORS_DEFAULT` if `mapCoord` is out of bounds). */
    [[nodiscard]] int getColorFromMap(const QPoint& mapCoord) const;

    /** @brief Maximum UTF-16 character length stored for a custom map name. */
    static constexpr int kMaxMapNameLength = 64;

    /** @brief Pushes an undoable command appending a zero-filled map and selecting it. */
    void mapAdd();
    /** @brief Pushes an undoable command duplicating the active map immediately after `_mapIndex` and selecting it. */
    void mapDuplicate();
    /** @brief Pushes an undoable command deleting the active map (no-op if `getMapCount() <= 1`). */
    void mapDelete();
    /** @brief Pushes an undoable command moving map `fromIndex` to `toIndex` across all map and color planes. */
    void mapMove(int fromIndex, int toIndex);
    /** @brief Pushes an undoable command renaming map `mapIndex` (empty string resets to default `Map N`). */
    void mapRename(int mapIndex, const QString& name);
    /** @brief Pushes an undoable `AddMapCommand` appending an imported map of `mapSize` (clamping tiles to `maxTiles() - 1` and trimming `mapName` to `kMaxMapNameLength`) with optional color planes, then selecting it. */
    void addImportedMap(
        const QSize& mapSize,
        MapBuffer mapCells,
        ColorMapBuffer colorCells = { },
        ScreenColorMapBuffer screenColorCells = { },
        const QString& mapName = QString());

    /**
     * @brief Computes a 4-connected flood-fill region via iterative breadth-first search (BFS).
     *
     * Uses an explicit `std::vector<QPoint>` queue and flat visited bitmask rather than recursion
     * so `4096 x 4096` maps (`16.7M` cells) never overflow the call stack.
     */
    [[nodiscard]] FloodFillPlan collectFloodFillRegion(
        const QPoint& startCoord,
        uint16_t targetTile,
        uint16_t replacementTile) const;

    void mapFill(const QPoint& coord, int tileIdx);
    void mapPaint(const QPoint& coord, int tileIdx, bool mergeable);
    /** @brief Pushes an undoable sparse batch write (`PaintMapCellsCommand`) for stamps, shapes, and terrains. */
    void mapPaintCells(
        const std::vector<MapCellEdit>& edits,
        bool mergeable = false,
        const QString& undoText = { });
    /** @brief Flips `region` (or the entire active map if empty) horizontally, including color planes. */
    void mapFlipHorizontally(const QRect& region = { });
    /** @brief Flips `region` (or the entire active map if empty) vertically, including color planes. */
    void mapFlipVertically(const QRect& region = { });
    /** @brief Wraps `region` (or the entire active map if empty) by `(dx, dy)` cells, including color planes. */
    void mapScroll(const QRect& region, int dx, int dy);
    /** @brief Crops all project maps and color planes to normalized, clamped `region` (undoable). */
    void mapCrop(const QRect& region);
    /** @brief Returns all cell coordinates in `mapIndex` (active map when `-1`) equal to `tileIndex`. */
    [[nodiscard]] std::vector<QPoint> findTileUsagesInMap(int tileIndex, int mapIndex = -1) const;
    /** @brief Returns total occurrences of `tileIndex` across all project maps. */
    [[nodiscard]] int countTileUsagesAcrossMaps(int tileIndex) const noexcept;
    /** @brief Returns all cell coordinates in `mapIndex` (active map when `-1`) whose tile references `charIndex`. */
    [[nodiscard]] std::vector<QPoint> findCharUsagesInMap(int charIndex, int mapIndex = -1) const;
    /** @brief Returns total map cells across all project maps whose tile references `charIndex`. */
    [[nodiscard]] int countCharUsagesAcrossMaps(int charIndex) const noexcept;
    /** @brief Pushes an undoable `FillMapRectCommand` setting `tileIdx` (and pen color in `PER_CHAR` mode) over normalized, clamped `region`. */
    void mapFillRect(const QRect& region, int tileIdx);
    /** @brief Pushes an undoable `FillMapRectIncrementalCommand` filling `region` row-major with `startTileIdx, startTileIdx+1, ...` (wrapping at `maxTiles()`). */
    void mapFillRectIncremental(const QRect& region, int startTileIdx);
    /** @brief Inserts a blank row at `row` across all project maps and color planes (undoable). */
    void mapInsertRow(int row);
    /** @brief Deletes row `row` across all project maps and color planes when height > 1 (undoable). */
    void mapDeleteRow(int row);
    /** @brief Inserts a blank column at `col` across all project maps and color planes (undoable). */
    void mapInsertColumn(int col);
    /** @brief Deletes column `col` across all project maps and color planes when width > 1 (undoable). */
    void mapDeleteColumn(int col);
    void mapClear(int tileIdx);
    /** @brief Pushes an undoable `PaintColorMapCommand` setting a single cell's `$D800` color in the active color map. */
    void colorMapPaint(const QPoint& coord, int color);
    /** @brief Pushes an undoable `PaintColorMapCommand` setting `$D800` colors over normalized, clamped `region`. */
    void colorMapPaint(const QRect& region, int color);
    /** @brief Pushes an undoable `PaintColorMapCommand` setting a single cell's packed Screen RAM color `(VmxHi << 4) | VmxLo` masked by `nibbleMask`. */
    void screenColorMapPaint(const QPoint& coord, uint8_t screenColor, uint8_t nibbleMask = 0xFFU);
    /** @brief Pushes an undoable `PaintColorMapCommand` setting packed Screen RAM colors masked by `nibbleMask` over normalized, clamped `region`. */
    void screenColorMapPaint(const QRect& region, uint8_t screenColor, uint8_t nibbleMask = 0xFFU);

    [[nodiscard]] bool isModified() const;
    void undo();
    void redo();
    [[nodiscard]] QUndoStack* getUndoStack() const noexcept { return _undoStack.get(); }
    [[nodiscard]] QUndoStack* undoStack() const noexcept { return _undoStack.get(); }
    void clearUndoStack();

    /** @brief Returns the number of addressable tiles (`1..maxAllowedTiles()` in `Arbitrary`, `activeCharCount() / (W * H)` in `Formulaic`). */
    [[nodiscard]] int maxTiles() const noexcept;
    /** @brief Returns `true` when explicit Arbitrary Tile Composition mode is active. */
    [[nodiscard]] bool isArbitraryTileLayout() const noexcept
    {
        return _tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY;
    }
    [[nodiscard]] bool isValidTileIndex(int tileIndex) const noexcept;
    /** @brief Resolves the character index (`0..activeCharCount() - 1`, or `-1` if out of bounds) at `(subX, subY)` within `tileIndex`. */
    [[nodiscard]] int getTileCharIndex(int tileIndex, int subX, int subY) const noexcept;
    /** @brief Returns sorted unique tile indices (`0..maxTiles() - 1`) referencing `charIndex` (matching physical slot in ECM). */
    [[nodiscard]] std::vector<int> tilesReferencingChar(int charIndex) const;
    /** @brief Returns total sub-cell occurrences referencing `charIndex` across all active tiles. */
    [[nodiscard]] int charUsageCount(int charIndex) const noexcept;
    /** @brief Returns the explicit row-major composition table (empty in `TILE_LAYOUT_FORMULA`). */
    [[nodiscard]] const std::vector<uint16_t>& tileTable() const noexcept { return _tileTable; }
    /** @brief Returns the monotonically incremented revision counter for `_tileTable` and tile layout changes. */
    [[nodiscard]] uint64_t tileTableRevision() const noexcept { return _tileTableRevision; }
    /** @brief Returns the top-left `(0, 0)` character index (`0..activeCharCount() - 1`) for `tileIndex`, clamped to `>= 0`. */
    [[nodiscard]] int getCharIndexFromTileIndex(int tileIndex) const noexcept;
    /** @brief Returns the owning tile index for `charIndex` (lowest referencing tile in `Arbitrary`, `0` if unused). */
    [[nodiscard]] int getTileIndexFromCharIndex(int charIndex) const noexcept;
    /** @brief Maps logical `charIndex` (`0..activeCharCount() - 1`) to its physical glyph slot (`0..63` in ECM, `0..activeCharCount() - 1` otherwise). */
    [[nodiscard]] int effectiveCharIndex(int charIndex) const noexcept;
    /** @brief Returns true when two sub-characters of `tileIndex` alias the same physical glyph slot. */
    [[nodiscard]] bool hasAliasedSubChars(int tileIndex) const noexcept;
    [[nodiscard]] const uint8_t* getCharAtIndex(int charIndex) const;

    void copyTileFromIndex(int tileIndex, uint8_t* buffer, int bufferSize) const;
    void copyTileToIndex(int tileIndex, const uint8_t* buffer, int bufferSize);

    [[nodiscard]] const CharsetBuffer& charset() const noexcept { return _charset; }
    [[nodiscard]] const CharsetBuffer& getCharsetBuffer() const noexcept { return _charset; }
    [[nodiscard]] const MapBuffer& map() const noexcept { return _currentMap(); }
    [[nodiscard]] const MapBuffer& getMapBuffer() const noexcept { return _currentMap(); }
    /** @brief Returns all project map buffers (`1..kMaxMaps`) in tab order. */
    [[nodiscard]] const std::vector<MapBuffer>& maps() const noexcept { return _maps; }
    /** @brief Returns the map buffer at `mapIndex`, clamped to `[0, getMapCount() - 1]`. */
    [[nodiscard]] const MapBuffer& mapAt(int mapIndex) const;
    /** @brief Returns the active map's parallel `$D800` color plane. */
    [[nodiscard]] const ColorMapBuffer& colorMap() const noexcept { return _currentColorMap(); }
    /** @brief Returns the active map's parallel `$D800` color plane. */
    [[nodiscard]] const ColorMapBuffer& getColorMapBuffer() const noexcept { return _currentColorMap(); }
    /** @brief Returns all project per-cell `$D800` color-map planes (`1..kMaxMaps`) in tab order. */
    [[nodiscard]] const std::vector<ColorMapBuffer>& colorMaps() const noexcept { return _colorMaps; }
    /** @brief Returns the per-cell color-map buffer at `mapIndex`, clamped to `[0, getMapCount() - 1]`. */
    [[nodiscard]] const ColorMapBuffer& colorMapAt(int mapIndex) const;
    /** @brief Returns the zero-based index of the active map (`0..getMapCount() - 1`). */
    [[nodiscard]] int getMapIndex() const noexcept { return _mapIndex; }
    /** @brief Returns the total number of maps in the project (`1..kMaxMaps`). */
    [[nodiscard]] int getMapCount() const noexcept { return static_cast<int>(_maps.size()); }
    /** @brief Returns all per-map custom names (empty strings mean default `Map N`) in tab order. */
    [[nodiscard]] const std::vector<QString>& mapNames() const noexcept { return _mapNames; }
    /** @brief Returns the custom name for `mapIndex`, or an empty string if unnamed or out of range. */
    [[nodiscard]] QString getMapName(int mapIndex) const;
    /** @brief Returns `true` when at least one map has a non-empty custom name. */
    [[nodiscard]] bool hasCustomMapNames() const noexcept;
    /** @brief Sets the custom name of `mapIndex` directly during file import without pushing an undo command. */
    void setMapNameDirect(int mapIndex, const QString& name);
    [[nodiscard]] const TileColorsBuffer& tileColors() const noexcept { return _tileColors; }
    [[nodiscard]] const TileColorsBuffer& getTileColors() const noexcept { return _tileColors; }
    /** @brief Returns the per-tile packed Screen RAM color table `(VmxHi << 4) | VmxLo`. */
    [[nodiscard]] const TileScreenColorsBuffer& tileScreenColors() const noexcept { return _tileScreenColors; }
    /** @brief Returns the per-character 4-bit `$D800` Color RAM table. */
    [[nodiscard]] const CharColorsBuffer& charColors() const noexcept { return _charColors; }
    /** @brief Returns the per-character packed Screen RAM color table (empty in Text/ECM modes). */
    [[nodiscard]] const CharScreenColorsBuffer& charScreenColors() const noexcept { return _charScreenColors; }
    /** @brief Returns `true` when any character color or screen color differs from its default. */
    [[nodiscard]] bool hasNonDefaultCharColors() const noexcept;
    /** @brief Returns the lazy per-character 4-bit material table (`0..15`, empty when all zero). */
    [[nodiscard]] const std::vector<uint8_t>& charMaterials() const noexcept { return _charMaterials; }
    /** @brief Returns the 4-bit material ID (`0..15`) for `charIndex` (`0` when unset or out of range). */
    [[nodiscard]] uint8_t getCharMaterial(int charIndex) const noexcept;
    /** @brief Returns `true` when any character has a non-zero material ID. */
    [[nodiscard]] bool hasNonDefaultCharMaterials() const noexcept;
    /** @brief Returns the lazy per-tile 8-bit tag table (`0..255`, empty when all zero). */
    [[nodiscard]] const std::vector<uint8_t>& tileTags() const noexcept { return _tileTags; }
    /** @brief Returns the 8-bit tag (`0..255`) for `tileIndex` (`0` when unset or out of range). */
    [[nodiscard]] uint8_t getTileTag(int tileIndex) const noexcept;
    /** @brief Returns `true` when any tile has a non-zero tag. */
    [[nodiscard]] bool hasNonDefaultTileTags() const noexcept;
    /** @brief Returns the lazy per-tile ASCII name table (`<= 32` chars, empty when all empty). */
    [[nodiscard]] const std::vector<QString>& tileNames() const noexcept { return _tileNames; }
    /** @brief Returns the sanitized name for `tileIndex` (empty string when unset or out of range). */
    [[nodiscard]] QString getTileName(int tileIndex) const;
    /** @brief Returns `true` when any tile has a non-empty name. */
    [[nodiscard]] bool hasNonDefaultTileNames() const noexcept;
    /** @brief Pushes an undoable `SetCharMaterialCommand` updating `charIndex`'s 4-bit material (`0..15`). */
    void setCharMaterial(int charIndex, uint8_t material);
    /** @brief Pushes an undoable `SetTileTagCommand` updating `tileIndex`'s 8-bit tag (`0..255`). */
    void setTileTag(int tileIndex, uint8_t tag);
    /** @brief Pushes an undoable `SetTileNameCommand` updating `tileIndex`'s sanitized ASCII name (`<= 32` chars). */
    void setTileName(int tileIndex, const QString& name);
    /** @brief Returns the 16-entry named & color-coded Material Vision palette. */
    [[nodiscard]] const vchar64::MaterialPalette& materialPalette() const noexcept { return _materialPalette; }
    /** @brief Returns `true` when the project's material palette differs from defaults. */
    [[nodiscard]] bool hasCustomMaterialPalette() const noexcept { return !_materialPalette.isDefault(); }
    /** @brief Pushes an undoable `SetMaterialPaletteCommand` updating the 16-entry material palette. */
    void setMaterialPalette(const vchar64::MaterialPalette& palette);
    /** @brief Directly sets `_materialPalette` without undo or signals (for importers/tests). */
    void setMaterialPaletteDirect(const vchar64::MaterialPalette& palette) { _materialPalette = palette; }
    /** @brief Returns the project's editor-only C64 Terrain Sets for autotiling. */
    [[nodiscard]] const std::vector<vchar64::TerrainSet>& terrainSets() const noexcept { return _terrainSets; }
    /** @brief Returns `true` when the project defines at least one Terrain Set. */
    [[nodiscard]] bool hasTerrainSets() const noexcept { return !_terrainSets.empty(); }
    /** @brief Pushes an undoable `SetTerrainSetsCommand` replacing `_terrainSets`. */
    void setTerrainSets(const std::vector<vchar64::TerrainSet>& sets);
    /** @brief Directly sets `_terrainSets` without undo or signals (for importers/tests). */
    void setTerrainSetsDirect(const std::vector<vchar64::TerrainSet>& sets);
    /** @brief Returns all project per-cell Screen RAM color planes (empty in Text/ECM modes; matches `_maps.size()` in Bitmap modes). */
    [[nodiscard]] const std::vector<ScreenColorMapBuffer>& screenColorMaps() const noexcept { return _screenColorMaps; }
    /** @brief Returns a pointer to the Screen RAM color plane at `mapIndex`, or `nullptr` when `_screenColorMaps` is empty. */
    [[nodiscard]] const ScreenColorMapBuffer* screenColorMapAt(int mapIndex) const noexcept;

    void resetCharsetBuffer() noexcept;

    /**
     * @brief Atomically replaces `_charset`, `_tileColors`, `_mapSize`, `_maps`, and `_colorMaps` from validated single-map buffers.
     *
     * Delegates to the multi-map overload, resetting `_maps` and `_colorMaps` to 1 map and
     * `_mapIndex = 0`. Passing empty `newColorCells` fills `_colorMaps[0]` with `TILE_COLORS_DEFAULT`;
     * non-empty `newColorCells` is validated for exact cell count and masked `& 0x0FU`.
     */
    [[nodiscard]] bool assignImportedBuffers(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const QSize& newMapSize,
        MapBuffer mapCells,
        ColorMapBuffer newColorCells = { });
    /**
     * @brief Atomically replaces `_charset`, `_tileColors`, `_mapSize`, `_maps`, and `_colorMaps` from validated multi-map buffers.
     *
     * Rejects empty/oversized map counts (`1..kMaxMaps`), out-of-range dimensions (`1..kMaxMapDim`),
     * mismatched buffer sizes, or aggregate totals exceeding `kMaxTotalMapCells` per plane without
     * mutating state. Passing empty `newColorMaps` fills each plane with `TILE_COLORS_DEFAULT`;
     * non-empty `newColorMaps` must match `maps` in count and dimensions and is masked `& 0x0FU`.
     */
    [[nodiscard]] bool assignImportedBuffers(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const QSize& newMapSize,
        std::vector<MapBuffer> maps,
        std::vector<ColorMapBuffer> newColorMaps = { });
    /**
     * @brief Atomically replaces tile properties, `_tileTable`, `_charset`, `_tileColors`, `_mapSize`, `_maps`, and `_colorMaps`.
     *
     * Validates `tileProperties`, `tileTable` length (`tileCount * W * H` in Arbitrary mode), and
     * all map/color-map buffers before mutating any field on `State`.
     */
    [[nodiscard]] bool assignImportedBuffers(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const QSize& newMapSize,
        std::vector<MapBuffer> maps,
        std::vector<ColorMapBuffer> newColorMaps,
        const TileProperties& tileProperties,
        std::vector<uint16_t> tileTable);
    /**
     * @brief Atomically validates and commits all buffers against `targetMode`, including Bitmap charsets (`<= 4,096` chars) and Screen RAM color planes.
     *
     * Validates `targetMode`, `charsetBuf` capacity (`<= maxChars(targetMode) * 8`), `tileProperties`
     * (`<= maxAllowedTiles(targetMode)`), `tileTable`, `maps`, `newColorMaps`, and `newScreenColorMaps`
     * before mutating any member of `State`.
     */
    [[nodiscard]] bool assignImportedBuffers(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const QSize& newMapSize,
        std::vector<MapBuffer> maps,
        std::vector<ColorMapBuffer> newColorMaps,
        const TileProperties& tileProperties,
        std::vector<uint16_t> tileTable,
        CharacterMode targetMode,
        TileScreenColorsBuffer tileScreenColors = { },
        std::vector<ScreenColorMapBuffer> newScreenColorMaps = { });
    /** @brief Atomically validates and commits all buffers when maps have variable per-map dimensions (v6). */
    [[nodiscard]] bool assignImportedBuffersVariableMaps(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        std::vector<QSize> mapSizes,
        std::vector<MapBuffer> maps,
        std::vector<ColorMapBuffer> newColorMaps,
        const TileProperties& tileProperties,
        std::vector<uint16_t> tileTable,
        CharacterMode targetMode,
        TileScreenColorsBuffer tileScreenColors = { },
        std::vector<ScreenColorMapBuffer> newScreenColorMaps = { });
    /**
     * @brief Replaces `_mapSize`, `_maps`, and `_colorMaps` with a single map at index 0; returns `false` on dimension mismatch.
     *
     * Passing empty `newColorCells` fills `_colorMaps[0]` with `TILE_COLORS_DEFAULT`; non-empty
     * `newColorCells` must match `cells.size()` and is masked `& 0x0FU`.
     */
    [[nodiscard]] bool replaceMap(
        const QSize& size,
        MapBuffer cells,
        ColorMapBuffer newColorCells = { });
    /**
     * @brief Replaces `_mapSize`, `_maps`, and `_colorMaps` with validated multi-map buffers at index 0; returns `false` on error.
     *
     * Passing empty `newColorMaps` fills each plane with `TILE_COLORS_DEFAULT`; non-empty
     * `newColorMaps` must match `maps` in count and dimensions and is masked `& 0x0FU`.
     */
    [[nodiscard]] bool replaceMaps(
        const QSize& size,
        std::vector<MapBuffer> maps,
        std::vector<ColorMapBuffer> newColorMaps = { });
    /**
     * @brief Atomically replaces ONLY the active map's cells and color planes without
     *        pushing onto `_undoStack`, emitting signals, or clearing `_mapEntityLayers`.
     *
     * Validates `mapSize` against `kMaxMapDim`, `kMaxMapCells`, and `canResizeActiveMapTo()`,
     * masks non-empty `colorCells` with `& 0x0FU` (default-filling if empty), updates
     * `_screenColorMaps[active]` in Bitmap mode (clearing it in Text/ECM), and clamps
     * existing active-map entity placements to `mapSize`.
     */
    [[nodiscard]] bool replaceActiveMapDirect(
        const QSize& mapSize,
        MapBuffer mapCells,
        ColorMapBuffer colorCells,
        ScreenColorMapBuffer screenColorCells = { });
    /** @brief Copies up to `CHAR_BUFFER_SIZE` bytes into `_charset` and zero-pads any trailing bytes. */
    void setCharsetBytes(const uint8_t* data, size_t byteCount) noexcept;
    /** @brief Copies up to `_tileColors.size()` bytes into `_tileColors` (4-bit masked) and fills remainder with `TILE_COLORS_DEFAULT`. */
    void setTileColorsDirect(const uint8_t* data, size_t count) noexcept;
    void setTileColorDirect(int tileIdx, uint8_t color) noexcept;
    /** @brief Copies up to `_tileScreenColors.size()` packed `(VmxHi << 4) | VmxLo` bytes and fills remainder with `kDefaultScreenColor`. */
    void setTileScreenColorsDirect(const uint8_t* data, size_t count) noexcept;
    void setTileScreenColorDirect(int tileIdx, uint8_t screenColor) noexcept;
    /** @brief Copies up to `_charColors.size()` 4-bit masked bytes and fills remainder with `TILE_COLORS_DEFAULT`. */
    void setCharColorsDirect(const uint8_t* data, size_t count) noexcept;
    void setCharColorDirect(int charIndex, uint8_t color) noexcept;
    /** @brief Copies up to `activeCharCount()` packed `(VmxHi << 4) | VmxLo` bytes into `_charScreenColors`. */
    void setCharScreenColorsDirect(const uint8_t* data, size_t count) noexcept;
    void setCharScreenColorDirect(int charIndex, uint8_t screenColor) noexcept;
    /** @brief Directly sets `_charMaterials` (`& kMaxCharMaterial`), keeping lazy-empty when all zero. */
    void setCharMaterialsDirect(const uint8_t* data, size_t count);
    void setCharMaterialDirect(int charIndex, uint8_t material);
    /** @brief Directly sets `_tileTags`, keeping lazy-empty when all zero. */
    void setTileTagsDirect(const uint8_t* data, size_t count);
    void setTileTagDirect(int tileIndex, uint8_t tag);
    /** @brief Directly sets sanitized `_tileNames`, keeping lazy-empty when all empty. */
    void setTileNamesDirect(const std::vector<QString>& names);
    void setTileNameDirect(int tileIndex, const QString& name);
    void setPenColorDirect(int pen, uint8_t color) noexcept;
    /** @brief Directly sets `_characterMode` without pushing an undo command or emitting signals (for importers/tests). */
    void setCharacterModeDirect(CharacterMode mode) noexcept { _characterMode = mode; }
    /** @brief Compatibility wrapper directly setting `_characterMode` to Multicolor or Hi-Res without undo or signals. */
    void setMulticolorModeDirect(bool enabled) noexcept
    {
        _characterMode = enabled ? CHARACTER_MODE_MULTICOLOR : CHARACTER_MODE_HIRES;
    }
    void setForegroundColorModeDirect(ForegroundColorMode mode) noexcept { _foregroundColorMode = mode; }
    [[nodiscard]] bool setTilePropertiesDirect(const TileProperties& properties) noexcept;
    /**
     * @brief Atomically updates `_tileProperties` and `_tileTable` without pushing onto
     *        `_undoStack` or emitting signals.
     *
     * Validates `props` against mode limits (`kMaxArbitraryTiles` in Text/ECM,
     * `kMaxBitmapTiles` in Bitmap), verifies `tileTable.size() == tileCount * W * H`
     * with every entry `< activeCharCount()` in `TILE_LAYOUT_ARBITRARY` (clearing
     * `tileTable` unconditionally in `TILE_LAYOUT_FORMULA`), preserves existing tile
     * colors while ensuring capacity, increments `_tileTableRevision`, trims tags/names,
     * normalizes `_fontKerning`, and clamps `_tileIndex` / `_charIndex`.
     */
    [[nodiscard]] bool setTileTableDirect(
        const TileProperties& props,
        std::vector<uint16_t> tileTable);
    void setExportPropertiesDirect(const ExportProperties& properties) noexcept { _exportProperties = properties; }
    /** @brief Directly sets and normalizes `_fontKerning` without undo or signals (for importers and tests). */
    void setFontKerningDirect(const vchar64::FontKerningTable& kerning);
    void setKeyboardMappingDirect(KeyboardMapping mapping) noexcept { _keyboardMapping = mapping; }

    /**
     * @brief Pushes an undoable `PasteCommand` from a validated `ClipboardPayload`.
     *
     * For `CopyRange::TILES`, `offset` is treated unconditionally as an explicit
     * destination `tileIndex` in both `Formulaic` and `Arbitrary` modes.
     *
     * @param tileRefsOnly When `true` in Arbitrary tile layout, pastes only tile char-index
     *        references and tile colors without overwriting destination charset pixels.
     */
    void paste(int offset, const ClipboardPayload& payload, bool tileRefsOnly = false);
    void cut(const CopyRange& copyRange);

    /** @brief Assigns `charIndex` (`0..activeCharCount() - 1`) to sub-cell `(subX, subY)` of `tileIndex` in `Arbitrary` mode via `SetTileCharCommand`. */
    void setTileCharIndex(int tileIndex, int subX, int subY, int charIndex, bool mergeable = false);
    /** @brief Appends a zero-filled tile at `maxTiles()` in `Arbitrary` mode via `AddTileCommand`. */
    void tileAdd();
    /** @brief Inserts a duplicate of `tileIndex` at `tileIndex + 1` in `Arbitrary` mode via `AddTileCommand`. */
    void tileDuplicate(int tileIndex);
    /** @brief Deletes `tileIndex` (when `maxTiles() > 1`) in `Arbitrary` mode via `DeleteTileCommand`. */
    void tileDelete(int tileIndex);
    /**
     * @brief Clones shared/self-aliased glyphs in `tileIndex` into unused charset slots via `DetachSharedTileCharsCommand`.
     * @return Number of detached sub-cells (`0` if unshared or if no free charset slots remain).
     */
    int tileDetachSharedChars(int tileIndex);
    /**
     * @brief Plans and applies lossless asset optimization in one undoable command.
     * @param options Optimization stages, tile sort mode, and index-0 pinning policy.
     * @param undoText Optional `QUndoCommand` description (defaults to `"Optimize Assets"` when empty).
     * @return Computed statistics; pushes nothing onto `_undoStack` when `stats.changed == false`.
     */
    vchar64::AssetOptimizationStats optimizeAssets(
        const vchar64::AssetOptimizationOptions& options,
        const QString& undoText = { });
    /**
     * @brief Applies a precomputed lossless asset optimization plan in one undoable command.
     * @param plan Plan previously computed by `vchar64::planAssetOptimization()` against this state.
     * @param undoText Optional `QUndoCommand` description (defaults to `"Optimize Assets"` when empty).
     * @return Plan statistics; pushes nothing onto `_undoStack` when `plan.stats.changed == false`.
     */
    vchar64::AssetOptimizationStats applyOptimizationPlan(
        vchar64::AssetOptimizationPlan plan,
        const QString& undoText = { });

    /**
     * @brief Checks whether `tileIndex` supports lossless 90-degree clockwise rotation.
     *
     * Rotation requires a square tile (`width == height`) in a `1bpp` mode (`Hi-Res` or
     * non-self-aliased `Extended Color`). Non-square tiles, `4x8` 2bpp Multicolor tiles
     * (non-square `2:1` pixel aspect ratio), and self-aliased ECM tiles return `false`.
     */
    [[nodiscard]] bool canRotateTile(int tileIndex) const noexcept;
    /**
     * @brief Reverses pixels horizontally across one 8-bit character row.
     *
     * Reverses all 8 individual bits in 1bpp modes (Hi-Res and Extended Color), or swaps
     * the four 2-bit pixel pairs (`[7:6] <-> [1:0]`, `[5:4] <-> [3:2]`) in Multicolor mode
     * so pen indices stay intact.
     */
    [[nodiscard]] static uint8_t reverseCharRowBits(uint8_t rowByte, bool isMulticolorTile) noexcept;

    void tilePaint(int tileIndex, const QPoint& point, int pen, bool mergeable = false);
    /** @brief Paints multiple pixel points onto `tileIndex` in one undoable/mergeable command (e.g. 2x2 brush). */
    void tilePaintPixels(int tileIndex, const QList<QPoint>& points, int pen, bool mergeable = false);
    /** @brief Performs 4-connected pixel flood fill on `tileIndex` starting at `pixelPos` with `pen`. */
    void tileFloodFill(int tileIndex, const QPoint& pixelPos, int pen);
    /** @brief Mirrors the left half of `tileIndex` horizontally onto the right half (undoable). */
    void tileReflectHorizontally(int tileIndex);
    /** @brief Mirrors the top half of `tileIndex` vertically onto the bottom half (undoable). */
    void tileReflectVertically(int tileIndex);
    /** @brief Swaps pixel values between `penA` and `penB` across `tileIndex` (undoable). */
    void tileSwapPens(int tileIndex, int penA, int penB);
    /** @brief Swaps pixel values between `penA` and `penB` across `charIndices` (undoable). */
    void charsSwapPens(const std::vector<int>& charIndices, int penA, int penB);
    /** @brief Swaps `charA` and `charB` (glyphs, per-char colors, materials) and auto-corrects references (undoable). */
    void swapChars(int charA, int charB);
    /** @brief Swaps `tileA` and `tileB` (composition/glyphs, colors, tags, names, kerning, terrains) and remaps all maps (undoable). */
    void swapTiles(int tileA, int tileB);
    /** @brief Inserts a blank glyph slot at `charIndex`, shifting higher glyphs up and remapping references (undoable). */
    void charInsertAt(int charIndex);
    /** @brief Deletes glyph slot `charIndex`, shifting higher glyphs down and remapping references (undoable). */
    void charDeleteAt(int charIndex);
    /** @brief Pushes an undoable `ReplaceCharsetCommand` replacing `_charset` bytes without altering metadata or maps (no-op on size mismatch or identical bytes). */
    void replaceCharset(const CharsetBuffer& newCharset);
    /**
     * @brief Pushes an undoable `ReplaceTilesetCommand` replacing tile properties,
     *        `_tileTable`, and optional tile/char foreground colors (clamping any
     *        out-of-range cells on existing maps cleanly and restoring losslessly on `undo()`).
     */
    void replaceTileset(
        const TileProperties& newTileProperties,
        const std::vector<uint16_t>& newTileTable,
        const TileColorsBuffer* newTileColors = nullptr,
        const CharColorsBuffer* newCharColors = nullptr,
        const ForegroundColorMode* newForegroundColorMode = nullptr);
    /**
     * @brief Pushes an undoable `ReplaceCharMaterialsCommand` replacing `_charMaterials`
     *        (4-bit masked, normalized to lazy-empty when all zero; no-op when unchanged).
     */
    void replaceCharMaterials(const std::vector<uint8_t>& newMaterials);
    void tileInvert(int tileIndex);
    void tileClear(int tileIndex);
    void tileFlipHorizontally(int tileIndex);
    void tileFlipVertically(int tileIndex);
    void tileRotate(int tileIndex);
    void tileShiftLeft(int tileIndex);
    void tileShiftRight(int tileIndex);
    void tileShiftUp(int tileIndex);
    void tileShiftDown(int tileIndex);

    [[nodiscard]] int tileGetPen(int tileIndex, const QPoint& position) const;

    [[nodiscard]] int getTileIndex() const noexcept { return _tileIndex; }
    [[nodiscard]] int getCharIndex() const noexcept { return _charIndex; }
    [[nodiscard]] KeyboardMapping getKeyboardMapping() const noexcept { return _keyboardMapping; }

    /** @brief Captures a clamped rectangular sub-grid of `_currentMap()` for undo restoration. */
    [[nodiscard]] MapRegionPatch captureMapPatch(const QRect& bounds) const;
    /** @brief Writes a previously captured `MapRegionPatch` back into `_currentMap()`. */
    void restoreMapPatch(const MapRegionPatch& patch);
    /** @brief Captures a single map cell's tile and color planes at `coord` for sparse brush undo. */
    [[nodiscard]] SparseMapCell captureSparseMapCell(const QPoint& coord) const;
    /** @brief Restores a list of previously captured sparse map cells into `_currentMap()`. */
    void restoreSparseMapCells(const std::vector<SparseMapCell>& cells, bool restoreScreenColors);
    /** @brief Restores `_charset`, 4-bit-masked `_tileColors`, optional `_tileTable`, optional `_tileScreenColors`, and optional per-char colors/materials from a pre-mutation snapshot. */
    void restoreCharsetAndColors(
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const std::vector<uint16_t>* tileTable = nullptr,
        const TileScreenColorsBuffer* tileScreenColors = nullptr,
        const CharColorsBuffer* charColors = nullptr,
        const CharScreenColorsBuffer* charScreenColors = nullptr,
        const std::vector<uint8_t>* charMaterials = nullptr);

signals:
    void fileLoaded();
    void tilePropertiesUpdated();
    /** @brief Emitted when `_tileTable` changes (`tileIndex >= 0` for single-tile cell edit, `-1` for bulk/layout change). */
    void tileCompositionUpdated(int tileIndex);
    void mapSizeUpdated();
    void mapContentUpdated();
    void bytesUpdated(int pos, int count);
    void tileUpdated(int tileIndex);
    void charsetUpdated();
    void colorPropertiesUpdated(int pen);
    void selectedPenChanged(int pen);
    /** @brief Emitted whenever the document's `CharacterMode` changes via command or undo/redo. */
    void characterModeChanged(State::CharacterMode mode);
    /** @brief Emitted when Multicolor status changes (entered or exited); kept alongside `characterModeChanged()`. */
    void multicolorModeToggled(bool enabled);
    void contentsChanged();
    void charIndexUpdated(int charIndex);
    void tileIndexUpdated(int tileIndex);
    /** @brief Emitted when the active map index changes via view switch, map add/delete, or cross-map undo/redo. */
    void mapIndexUpdated(int mapIndex);
    /** @brief Emitted when any custom map name changes via rename or undo/redo. */
    void mapNamesUpdated();
    /** @brief Emitted when `_fontKerning` changes via command, tile edit, optimization, or undo/redo. */
    void fontKerningUpdated();
    /** @brief Emitted when a character's per-char `$D800` or Screen RAM color changes (`charIndex >= 0` for one char, `-1` for bulk). */
    void charColorUpdated(int charIndex);
    /** @brief Emitted when a character's 4-bit material changes (`charIndex >= 0` for one char, `-1` for bulk). */
    void charMaterialUpdated(int charIndex);
    /** @brief Emitted when a tile's 8-bit tag changes (`tileIndex >= 0` for one tile, `-1` for bulk). */
    void tileTagUpdated(int tileIndex);
    /** @brief Emitted when a tile's name changes (`tileIndex >= 0` for one tile, `-1` for bulk). */
    void tileNameUpdated(int tileIndex);
    /** @brief Emitted when the 16-entry Material Vision palette changes. */
    void materialPaletteUpdated();
    /** @brief Emitted when the project's Terrain Sets change. */
    void terrainSetsUpdated();
    /** @brief Emitted when Flexi-Grid room settings change. */
    void flexiGridUpdated();
    /** @brief Emitted when entity types, placed entities, or trigger zones change. */
    void entityLayerUpdated();
    /** @brief Emitted when tile or charset cycle animations change. */
    void animationsUpdated();
    /** @brief Emitted when the hardware sprite bank changes. */
    void spriteBankUpdated();
    /** @brief Emitted when the target hardware profile changes. */
    void hardwareProfileUpdated();
    /** @brief Emitted when the Text Mode key map configuration changes. */
    void keyMapUpdated();

public slots:
    /** @brief Selects `charIndex` (`0..activeCharCount() - 1`); updates `_tileIndex` in `Formulaic` mode, or preserves `_tileIndex` in `Arbitrary` mode. */
    void setCharIndex(int charIndex);
    void setTileIndex(int tileIndex);
    /** @brief Switches the active map to clamped `mapIndex` without pushing an undo command or marking modified, syncing `_mapSize` and notifying listeners of size, color-override, and content changes. */
    void setMapIndex(int mapIndex);

protected:
    [[nodiscard]] CharGlyph getCharFromTile(int tileIndex, int x, int y) const;
    void setCharForTile(int tileIndex, int x, int y, const CharGlyph& chr);

    void setupDefaultMap();

    /** @brief Returns a mutable reference to the active map buffer, clamped within `_maps`. */
    [[nodiscard]] MapBuffer& _currentMap() noexcept;
    /** @brief Returns a const reference to the active map buffer, clamped within `_maps`. */
    [[nodiscard]] const MapBuffer& _currentMap() const noexcept;
    /** @brief Returns a mutable reference to the active color-map buffer, clamped within `_colorMaps`. */
    [[nodiscard]] ColorMapBuffer& _currentColorMap() noexcept;
    /** @brief Returns a const reference to the active color-map buffer, clamped within `_colorMaps`. */
    [[nodiscard]] const ColorMapBuffer& _currentColorMap() const noexcept;

    void _setCharIndex(int charIndex);
    void _setTileIndex(int tileIndex);
    /** @brief Updates `_mapIndex` to clamped `mapIndex`, synchronizes `_mapSize` from `_mapSizes`, and emits `mapIndexUpdated()`, `mapSizeUpdated()`, and `colorPropertiesUpdated()` when dimensions or map color overrides change (without emitting `mapContentUpdated()`). */
    void _setMapIndex(int mapIndex);
    /** @brief Removes map `mapIndex` (keeping at least one map), selects `nextMapIndex` (or `mapIndex`), and emits map, size, color-override, entity, and content signals once. */
    void _mapDelete(int mapIndex, int nextMapIndex = -1);
    void _mapMove(int fromIndex, int toIndex);
    /** @brief Updates map `mapIndex`'s custom name and emits `mapNamesUpdated()` + `contentsChanged()`. */
    void _setMapName(int mapIndex, const QString& name);
    /** @brief Inserts `map` and optional color planes, `mapName`, `mapSize`, `colorOverride`, and `entityLayer` (pointer defaults preserve aggregate semantics for lossless `DeleteMapCommand::undo()`) at clamped `mapIndex`, selects it, and emits map/size/color/entity/content signals once. */
    void _mapInsert(
        int mapIndex,
        const MapBuffer& map,
        const ColorMapBuffer& colorCells = { },
        const ScreenColorMapBuffer& screenColorCells = { },
        const QString& mapName = QString(),
        const QSize& mapSize = QSize(),
        const MapColorOverride* colorOverride = nullptr,
        const vchar64::MapEntityLayer* entityLayer = nullptr);
    /** @brief Atomically restores all `_maps`, `_colorMaps`, optional `_screenColorMaps`, and `_mapSize` for `SetMapSizeCommand::undo()`. */
    void _restoreMaps(
        const std::vector<MapBuffer>& maps,
        const std::vector<ColorMapBuffer>& colorMaps,
        const QSize& size,
        const std::vector<ScreenColorMapBuffer>* screenColorMaps = nullptr);

    void _pasteCharsPayload(int dstCharStart, const ClipboardPayload& payload);
    void _pasteTilesPayload(int dstTileIndex, const ClipboardPayload& payload, bool tileRefsOnly = false);
    void _pasteMap(
        int dstOffset,
        const CopyRange& copyRange,
        const uint16_t* origBuffer,
        const uint8_t* colorBuffer = nullptr,
        const uint8_t* screenColorBuffer = nullptr);
    void _cutChars(const CopyRange& copyRange);
    void _cutTiles(const CopyRange& copyRange);
    void _setTileCharIndex(int tileIndex, int subX, int subY, uint16_t charIndex);
    void _setTileTableRow(int tileIndex, const std::vector<uint16_t>& chars);
    void _tileInsert(
        int insertIndex,
        const std::vector<uint16_t>& tileChars,
        uint8_t tileColor,
        const std::vector<MapBuffer>* restoreMaps = nullptr,
        int selectTileIndex = -1,
        uint8_t tileScreenColor = kDefaultScreenColor,
        const vchar64::GlyphSpacingMetric* insertedMetric = nullptr,
        const vchar64::FontKerningTable* restoreKerning = nullptr,
        uint8_t tileTag = 0U,
        const QString& tileName = QString());
    void _tileRemove(
        int removeIndex,
        int nextTileIndex,
        const std::vector<MapBuffer>* restoreMaps = nullptr,
        const vchar64::FontKerningTable* restoreKerning = nullptr,
        bool remapMaps = false);
    void _applyDetachTileChars(
        int tileIndex,
        const std::vector<uint16_t>& rowChars,
        const std::vector<DetachSlotUpdate>& slotUpdates);
    void _restoreTileProperties(
        const TileProperties& properties,
        const std::vector<uint16_t>& tileTable,
        const std::vector<MapBuffer>& maps,
        const vchar64::FontKerningTable* restoreKerning = nullptr,
        const std::vector<uint8_t>* restoreTileTags = nullptr,
        const std::vector<QString>* restoreTileNames = nullptr);
    /**
     * @brief Atomically restores full document state after undoing a Bitmap/Text mode switch.
     */
    void _restoreCharacterModeSnapshot(
        CharacterMode mode,
        const CharsetBuffer& charsetBuf,
        const TileColorsBuffer& tileColorsBuf,
        const TileScreenColorsBuffer& tileScreenColorsBuf,
        const std::vector<ScreenColorMapBuffer>& screenColorMaps,
        const std::vector<uint16_t>& tileTable,
        const TileProperties& tileProperties,
        const std::vector<MapBuffer>& maps,
        int charIndex,
        int tileIndex,
        const vchar64::FontKerningTable* restoreKerning = nullptr,
        const CharColorsBuffer* charColors = nullptr,
        const CharScreenColorsBuffer* charScreenColors = nullptr,
        const std::vector<uint8_t>* charMaterials = nullptr,
        const std::vector<uint8_t>* tileTags = nullptr,
        const std::vector<QString>* tileNames = nullptr);
    /**
     * @brief Atomically applies an `AssetOptimizationSnapshot` and emits model/view refresh signals.
     *
     * Materializes any missing Arbitrary `_tileTable` against the prior layout before updating
     * `_tileProperties`, clamps `_tileIndex`/`_charIndex` prior to `tilePropertiesUpdated()`,
     * and emits cursor/mode signals unconditionally so views refresh even if numeric indices match.
     */
    void _applyOptimizationSnapshot(const AssetOptimizationSnapshot& snapshot);

    void _tileInvert(int tileIndex);
    void _tileClear(int tileIndex);
    void _tileFlipHorizontally(int tileIndex);
    void _tileFlipVertically(int tileIndex);
    void _tileReflectHorizontally(int tileIndex);
    void _tileReflectVertically(int tileIndex);
    void _tileFloodFill(int tileIndex, const QPoint& pixelPos, int pen);
    void _charsSwapPens(const std::vector<int>& charIndices, int penA, int penB);
    [[nodiscard]] FullAssetSnapshot _captureFullAssetSnapshot() const;
    void _restoreFullAssetSnapshot(const FullAssetSnapshot& snapshot);
    void _swapChars(int charA, int charB);
    void _swapTiles(int tileA, int tileB);
    void _charInsertAt(int charIndex);
    void _charDeleteAt(int charIndex);
    void _setMaterialPalette(const vchar64::MaterialPalette& palette);
    void _setTerrainSets(const std::vector<vchar64::TerrainSet>& sets);
    void _setActiveMapSize(const QSize& mapSize);
    void _restoreSingleMap(
        int mapIndex,
        const QSize& mapSize,
        const MapBuffer& mapCells,
        const ColorMapBuffer& colorCells,
        const ScreenColorMapBuffer* screenColorCells,
        const vchar64::MapEntityLayer& entityLayer);
    void _restoreMapsVariable(
        const std::vector<MapBuffer>& maps,
        const std::vector<ColorMapBuffer>& colorMaps,
        const std::vector<QSize>& mapSizes,
        const std::vector<ScreenColorMapBuffer>* screenColorMaps,
        const std::vector<vchar64::MapEntityLayer>& entityLayers);
    void _setMapColorOverride(int mapIndex, const MapColorOverride& overrideConfig);
    void _setFlexiGrid(const FlexiGridConfig& config);
    void _setEntityTypes(const std::vector<vchar64::EntityType>& types);
    void _setMapEntityLayer(int mapIndex, const vchar64::MapEntityLayer& layer);
    void _setAnimationSet(const vchar64::AnimationSet& animSet);
    void _setSpriteBank(const vchar64::SpriteBank& bank);
    void _setHardwarePlatform(vchar64::HardwarePlatform platform);
    void _setKeyMapConfig(const vchar64::KeyMapConfig& config);
    /** @brief Replaces `_charset` bytes directly (requiring an exact size match) and emits `charsetUpdated()` + `contentsChanged()`. */
    void _replaceCharset(const CharsetBuffer& charsetBuf);
    [[nodiscard]] TilesetSnapshot _captureTilesetSnapshot() const;
    void _restoreTilesetSnapshot(const TilesetSnapshot& snapshot);
    void _replaceCharMaterials(const std::vector<uint8_t>& materials);
    void _applyMapCellEdits(const std::vector<MapCellEdit>& edits);
    void _transformMapRegion(const QRect& region, MapRegionTransform transform);
    void _cropMaps(const QRect& region);
    void _tileRotate(int tileIndex);
    void _tileShiftLeft(int tileIndex);
    void _tileShiftRight(int tileIndex);
    void _tileShiftUp(int tileIndex);
    void _tileShiftDown(int tileIndex);

    void _applyTilePoints(int tileIndex, const QList<QPoint>& points, int pen);
    [[nodiscard]] int _resolveLeadCharForTile(int tileIndex) const noexcept;
    void _setCharacterMode(CharacterMode mode);
    void _setForegroundColorMode(ForegroundColorMode mode);
    void _setColorForPen(int pen, int color, int tileIdx);
    void _setColorForPenForChar(int pen, int color, int charIndex);
    void _setCharMaterial(int charIndex, uint8_t material);
    void _setTileTag(int tileIndex, uint8_t tag);
    void _setTileName(int tileIndex, const QString& name);
    void _setTileProperties(const TileProperties& properties);
    void _setExportProperties(const ExportProperties& properties);
    void _setFontKerning(const vchar64::FontKerningTable& kerning);

    void _setMapSize(const QSize& mapSize);
    void _setMap(const MapBuffer& mapCells, const QSize& size);
    /** @brief Replaces the active map's `$D800` color plane with `& 0x0FU`-masked `colorCells` when `size == _mapSize`. */
    void _setColorMap(const ColorMapBuffer& colorCells, const QSize& size);
    /** @brief Replaces the active map's Screen RAM color plane when `_screenColorMaps` is allocated and `size == _mapSize`. */
    void _setScreenColorMap(const ScreenColorMapBuffer& screenColorCells, const QSize& size);
    /** @brief Restores tile, optional color, and optional screen-color planes on the active map with a single signal pair. */
    void _restoreActiveMapPlanes(
        const MapBuffer& mapCells,
        const ColorMapBuffer* colorCells,
        const ScreenColorMapBuffer* screenColorCells,
        const QSize& size);
    void _mapClear(
        int tileIdx,
        bool applyColor = false,
        uint8_t fgColor = TILE_COLORS_DEFAULT,
        bool applyScreenColor = false,
        uint8_t screenColor = kDefaultScreenColor);
    /** @brief Writes `& 0x0FU`-masked `color` across `region` (normalized and clipped) in the active color map. */
    void _colorMapPaint(const QRect& region, int color);
    /** @brief Writes packed `screenColor` masked by `nibbleMask` across `region` (normalized and clipped) in the active Screen RAM color map. */
    void _screenColorMapPaint(const QRect& region, uint8_t screenColor, uint8_t nibbleMask = 0xFFU);
    void _applyMapPoints(
        const QList<QPoint>& coords,
        uint16_t tileIdx,
        bool applyColor = false,
        uint8_t fgColor = TILE_COLORS_DEFAULT,
        bool applyScreenColor = false,
        uint8_t screenColor = kDefaultScreenColor);
    void _applyFloodFillCoords(
        const std::vector<QPoint>& coords,
        uint16_t replacementTile,
        bool applyColor = false,
        uint8_t fgColor = TILE_COLORS_DEFAULT,
        bool applyScreenColor = false,
        uint8_t screenColor = kDefaultScreenColor);
    void _fillMapRect(
        const QRect& bounds,
        uint16_t value,
        bool applyColor = false,
        uint8_t colorValue = TILE_COLORS_DEFAULT,
        bool applyScreenColor = false,
        uint8_t screenColorValue = kDefaultScreenColor);
    void _fillMapRectIncremental(
        const QRect& bounds,
        uint16_t startTileIdx,
        bool applyColor = false,
        uint8_t colorValue = TILE_COLORS_DEFAULT,
        bool applyScreenColor = false,
        uint8_t screenColorValue = kDefaultScreenColor);
    void _insertMapRow(int row);
    void _deleteMapRow(int row);
    void _restoreMapRow(
        int row,
        const std::vector<MapBuffer>& rows,
        const std::vector<ColorMapBuffer>& colorRows,
        const std::vector<ScreenColorMapBuffer>& screenRows);
    void _insertMapColumn(int col);
    void _deleteMapColumn(int col);
    void _restoreMapColumn(
        int col,
        const std::vector<MapBuffer>& cols,
        const std::vector<ColorMapBuffer>& colorCols,
        const std::vector<ScreenColorMapBuffer>& screenCols);

    CharsetBuffer _charset;
    TileColorsBuffer _tileColors;
    TileScreenColorsBuffer _tileScreenColors; // Packed per-tile `(VmxHi << 4) | VmxLo` Screen RAM colors.
    CharColorsBuffer _charColors; // Per-character 4-bit `$D800` Color RAM entries (`activeCharCount()`).
    CharScreenColorsBuffer _charScreenColors; // Per-character packed `(VmxHi << 4) | VmxLo` Screen RAM colors (empty in Text/ECM).
    std::vector<uint8_t> _charMaterials; // Lazy per-character 4-bit material IDs (`0..15`, empty when all zero).
    std::vector<uint8_t> _tileTags; // Lazy per-tile 8-bit tags (`0..255`, empty when all zero).
    std::vector<QString> _tileNames; // Lazy per-tile sanitized ASCII names (`<= 32` chars, empty when all empty).
    std::vector<MapBuffer> _maps; // 1..kMaxMaps 16-bit map buffers (`_maps[i]` has size `_mapSizes[i]`).
    std::vector<ColorMapBuffer> _colorMaps; // Parallel 4-bit C64 $D800 color planes (`_colorMaps.size() == _maps.size()`).
    std::vector<ScreenColorMapBuffer> _screenColorMaps; // Parallel Screen RAM color planes (empty in Text/ECM; matches `_maps` in Bitmap).
    std::vector<QString> _mapNames; // Parallel custom map names (empty string = default `Map N`).
    std::vector<QSize> _mapSizes; // Parallel per-map dimensions (`_mapSizes[_mapIndex] == _mapSize`).
    std::vector<MapColorOverride> _mapColorOverrides; // Parallel per-map `$D021`–`$D024` overrides.
    std::vector<vchar64::MapEntityLayer> _mapEntityLayers; // Parallel per-map entity & trigger zone layers.
    std::vector<uint16_t> _tileTable; // Row-major `tileCount * W * H` character indices (`0..maxChars() - 1`) in Arbitrary mode.
    uint64_t _tileTableRevision = 0ULL; // Monotonic counter bumped on `_tileTable` or layout mutations for cache invalidation.
    int _mapIndex = 0; // Zero-based index of the active map in `_maps`.
    QSize _mapSize { 40, 25 };

    CharacterMode _characterMode = CHARACTER_MODE_HIRES;
    ForegroundColorMode _foregroundColorMode = FOREGROUND_COLOR_GLOBAL;

    int _selectedPen = PEN_FOREGROUND;
    std::array<uint8_t, PEN_MAX> _penColors { 1U, 5U, 7U, 11U, 6U };

    TileProperties _tileProperties { QSize(1, 1), 1 };

    int _charIndex = 0;
    int _tileIndex = 0;

    QString _loadedFilename;
    QString _savedFilename;
    QString _exportedFilename;

    ExportProperties _exportProperties { };
    vchar64::FontKerningTable _fontKerning;
    vchar64::MaterialPalette _materialPalette;
    std::vector<vchar64::TerrainSet> _terrainSets;
    FlexiGridConfig _flexiGrid;
    std::vector<vchar64::EntityType> _entityTypes;
    vchar64::AnimationSet _animationSet;
    vchar64::SpriteBank _spriteBank;
    vchar64::HardwarePlatform _hardwarePlatform = vchar64::HardwarePlatform::kC64VicII;
    vchar64::KeyMapConfig _keyMapConfig;

    std::unique_ptr<QUndoStack> _undoStack;

    KeyboardMapping _keyboardMapping = KEYBOARD_MAPPING_C64;
};
