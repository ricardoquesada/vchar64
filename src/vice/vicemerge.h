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
 * @file vicemerge.h
 * @brief Headless selective asset filtering, compatibility checks, and atomic
 *        undoable VICE snapshot merge engine (`vchar64_vice`).
 *
 * Links strictly against `vchar64_core`, `Qt6::Core`, and `Qt6::Gui` (zero
 * `Qt6::Widgets`, `Qt6::Network`, or `Preferences` dependencies) so all merge
 * invariants are exhaustively testable under `QTEST_GUILESS_MAIN`.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QImage>
#include <QSize>
#include <QString>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "state.h"
#include "vice/viceripper.h"

namespace vchar64 {

/** @brief Strategy for merging a VICE screen map into an existing project. */
enum class ViceMapMergeMode : uint8_t {
    kAddNewMapTab = 0, /**< Append the ripped map as a new map tab and select it. */
    kReplaceActiveMap = 1, /**< Resize (if needed) and overwrite only the active map. */
};

/** @brief Strategy for merging ripped VICE hardware sprites into an existing sprite bank. */
enum class ViceSpriteMergeMode : uint8_t {
    kAppend = 0, /**< Append incoming sprites after existing sprites, preserving animations. */
    kReplace = 1, /**< Replace all sprites and `$D025`/`$D026`, clearing stale animations. */
};

/** @brief User-selected asset subset and merge strategies for `ApplyViceMergeToState()`. */
struct ViceMergeSelection {
    bool importCharset = false; /**< Replace target's charset bytes while preserving metadata and maps. */
    bool importTileset = false; /**< Replace target's tileset composition (`TileProperties`, `_tileTable`, and optional tile/char colors). */
    bool importMaterials = false; /**< Replace target's 256-entry 4-bit `_charMaterials` table. */
    bool importMap = false; /**< Merge the ripped map via `mapMode`. */
    ViceMapMergeMode mapMode = ViceMapMergeMode::kAddNewMapTab;
    QString newMapName; /**< Optional custom tab name when `mapMode == kAddNewMapTab` (trimmed/capped to `State::kMaxMapNameLength`). */
    bool importVicColors = false; /**< Update `$D021`..`$D024` (or `$D021` only in Bitmap Multicolor targets). */
    bool importSprites = false; /**< Merge cherry-picked sprites via `spriteMode`. */
    ViceSpriteMergeMode spriteMode = ViceSpriteMergeMode::kAppend;
    bool updateSharedSpriteColors = false; /**< Adopt incoming `$D025`/`$D026` on Append (always true on Replace or empty target bank). */
    bool importEntities = false; /**< Append linked map entities onto the destination map (requires `importSprites`). */
};

/** @brief Self-contained snapshot assets staged for incremental merge into a `State`. */
struct ViceMergePayload {
    State::CharsetBuffer charset; /**< `2,048` bytes in Text/ECM modes. */
    QSize mapSize { 40, 25 };
    State::MapBuffer mapCells;
    State::ColorMapBuffer colorCells; /**< Optional `$D800` 4-bit colors parallel to `mapCells`; empty defaults to `State::TILE_COLORS_DEFAULT`. */
    State::TileProperties tileProperties { }; /**< Source tile dimensions and layout validated by `CheckViceMergeCompatibility()`. */
    std::vector<uint16_t> tileTable; /**< Arbitrary tile-composition table (`numTiles * W * H`) when `tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY`. */
    State::TileColorsBuffer tileColors; /**< Optional per-tile foreground colors (`One Per Tile`). */
    State::CharColorsBuffer charColors; /**< Optional per-char foreground colors (`Per Char (Charset)`). */
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    bool hasExplicitTileOrCharColors = false; /**< True when tile/char colors came from an explicit RAM table or tile rip and should be applied with `importTileset`. */
    std::vector<uint8_t> charMaterials; /**< Optional 256-byte 4-bit character materials table. */
    bool isBitmapSource = false;
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U }; /**< `$D021`..`$D024`. */
    SpriteBank sprites; /**< Already filtered to cherry-picked indices. */
    std::vector<vice::ViceSpriteMeta> spriteMeta; /**< Parallel to `sprites.sprites` (used to project entity coordinates onto destination tiles). */
    std::vector<EntityType> entityTypes; /**< Filtered and remapped to `sprites`. */
    MapEntityLayer entityLayer; /**< Placements re-projected from `spriteMeta` or clamped to destination map bounds. */
    bool preservePreprojectedEntityCoords = false; /**< When true (e.g. cropped map finalization), keep pre-projected `entityLayer` coordinates (clamped to destination map bounds) instead of re-projecting from uncropped `spriteMeta.vicX`/`vicY`. */
};

/** @brief Asset-level compatibility report for merging a `ViceMergePayload` into a target `State`. */
struct ViceMergeCompatibility {
    bool canMergeCharset = true;
    bool canMergeTileset = true;
    bool canMergeMaterials = true;
    bool canMergeMap = true;
    bool canMergeMapIfTilesetImported = true; /**< True when `importMap` becomes compatible if `importTileset` is also selected. */
    bool canMergeVicColors = true;
    bool vicColorsBgOnly = false; /**< True in Bitmap Multicolor targets (`$D021` only). */
    QString incompatibilityReason;
};

/** @brief Candidate level-map hypothesis detected inside a 64 KiB C64 RAM dump. */
struct ViceMapCandidate {
    uint16_t address = 0x0000U; /**< Start address in 64 KiB RAM (`$0000`–`$FFFF`). */
    int width = 16; /**< Candidate map width in tiles/characters. */
    int height = 16; /**< Candidate map height in tiles/characters. */
    int byteLength = 0; /**< Contiguous valid RAM run length in bytes. */
    int distinctValues = 0; /**< Distinct tile/character indices observed in the run. */
    double score = 0.0; /**< Spatial coherence + structural ranking score (higher is better). */
};

/** @brief Cached micro-thumbnails (`tileWidth x tileHeight` px each) for fast map overview and candidate rendering. */
struct ViceTileMicroAtlas {
    int tileWidth = 1;
    int tileHeight = 1;
    QRgb backgroundRgb = 0xFF000000U;
    std::vector<QImage> tiles;
};

/** @brief C64 VIC-II visible screen border origins (`X=24`, `Y=50`) and 24x21 sprite center offsets (`+12`, `+10`). */
inline constexpr int kVicBorderOriginX = 24;
inline constexpr int kVicBorderOriginY = 50;
inline constexpr int kVicSpriteCenterOffsetX = 12;
inline constexpr int kVicSpriteCenterOffsetY = 10;

/**
 * @brief Projects a single VIC-II hardware sprite coordinate onto a clamped
 *        destination map cell index in `[0, mapExtent - 1]`.
 *
 * Computes `clamp((vicCoord - borderOrigin + spriteHalfExtent) / cellPx, 0, mapExtent - 1)`,
 * clamping non-positive shifted coordinates directly to `0` before division.
 */
[[nodiscard]] int ProjectVicCoordToCell(
    int vicCoord,
    int borderOrigin,
    int spriteHalfExtent,
    int cellPx,
    int mapExtent) noexcept;

/**
 * @brief Filters `sourceBank` (plus optional parallel `sourceMeta` and entity data)
 *        to indices where `selectedMask[i] == true`.
 *
 * Remaps surviving `overlaySpriteIndex` and `EntityType::spriteIndex` into the
 * compacted index space, resets broken/self/out-of-bounds overlay links to `-1`,
 * and drops entity types and placements whose sprite was excluded. Staging into
 * local buffers makes input/output pointer aliasing safe; when zero sprites
 * survive, `outFilteredLayer` is returned empty (including trigger zones).
 */
[[nodiscard]] SpriteBank FilterSelectedSprites(
    const SpriteBank& sourceBank,
    const std::vector<bool>& selectedMask,
    const std::vector<vice::ViceSpriteMeta>* sourceMeta = nullptr,
    const std::vector<EntityType>* sourceEntityTypes = nullptr,
    const MapEntityLayer* sourceEntityLayer = nullptr,
    std::vector<vice::ViceSpriteMeta>* outFilteredMeta = nullptr,
    std::vector<EntityType>* outFilteredTypes = nullptr,
    MapEntityLayer* outFilteredLayer = nullptr);

/**
 * @brief Merges `incoming` into `existing` using Append or Replace mode.
 *
 * On `kAppend`: preserves `existing.animations`, clamps total count at
 * `SpriteBank::kMaxSprites` (`256`), sanitizes out-of-bounds/self/truncated
 * incoming `overlaySpriteIndex` to `-1` before shifting by `baseOffset`, and
 * adopts incoming `$D025`/`$D026` when `updateSharedColors || existing.sprites.empty()`.
 * On `kReplace`: replaces sprites (clamped to `256`) and `$D025`/`$D026`, clears
 * stale `animations`, and sanitizes incoming overlays. Optional `outBaseOffset`
 * receives the first inserted sprite slot (`0` on Replace), and `outAppendedCount`
 * receives the number of incoming sprites actually retained after capping.
 */
[[nodiscard]] SpriteBank MergeSpriteBanks(
    const SpriteBank& existing,
    const SpriteBank& incoming,
    ViceSpriteMergeMode mode,
    bool updateSharedColors,
    size_t* outBaseOffset = nullptr,
    size_t* outAppendedCount = nullptr);

/**
 * @brief Checks compatibility of `payload` against `target`.
 *
 * - Bitmap source OR Bitmap target -> `canMergeCharset = false`, `canMergeMap = false`.
 * - Bitmap Hi-Res target -> `canMergeVicColors = false`;
 *   Bitmap Multicolor target -> `canMergeVicColors = true`, `vicColorsBgOnly = true`.
 * - Text/ECM target: `canMergeMap` requires matching tile dimensions (`W x H`) and
 *   requires `target.isArbitraryTileLayout()` for Arbitrary multi-char (`W * H > 1`)
 *   Tile Table payloads.
 */
[[nodiscard]] ViceMergeCompatibility CheckViceMergeCompatibility(
    const State& target,
    const ViceMergePayload& payload);

/**
 * @brief Pre-validates all bounds, compatibility, and no-op conditions before
 *        opening a `QUndoStack` macro, then executes selected merges atomically.
 *
 * Fails with zero mutations if any constraint fails, and returns `ok(report)`
 * without opening a macro if no selected section changes `target` (preventing
 * empty Qt 6 undo macros that dirty clean documents and clear Redo history).
 * Commands execute in deterministic order inside `"Import from VICE Snapshot"`:
 * `importCharset -> importTileset -> importMaterials -> importMap -> importVicColors -> importSprites -> importEntities`
 * so tileset geometry updates before map insertion, newly added map tabs receive
 * base VIC colors (rather than editing an older map's `MapColorOverride`), and
 * entity placements project onto final map bounds and remapped sprite indices.
 */
[[nodiscard]] Result<ImportReport> ApplyViceMergeToState(
    State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection);

/**
 * @brief Scans a 64 KiB C64 RAM dump for contiguous regions whose byte values
 *        lie within `[0, maxTileIndex]` and ranks candidate `(address, width, height)`
 *        map hypotheses by excess 2D spatial autocorrelation.
 *
 * Regions overlapping `excludeRanges` (`{startAddress, byteLength}` pairs, such
 * as known charset or tile-table buffers) and long zero-padded gaps are skipped.
 * When `cancelFlag` becomes true during execution, aborts cooperatively and
 * returns an empty candidate list.
 */
[[nodiscard]] std::vector<ViceMapCandidate> ScanViceMapCandidates(
    const uint8_t* ram64k,
    int maxTileIndex,
    const std::vector<std::pair<int, int>>& excludeRanges = { },
    int maxCandidates = 12,
    const std::atomic<bool>* cancelFlag = nullptr);

/**
 * @brief Estimates how many consecutive rows of `mapWidth` cells starting at
 *        `mapAddress` stay within `[0, maxTileIndex]` without wrapping past `$FFFF`.
 */
[[nodiscard]] int EstimateViceMapHeight(
    const uint8_t* ram64k,
    uint16_t mapAddress,
    int mapWidth,
    int maxTileIndex,
    bool map16BitLE = false);

/** @brief Precomputes one `tileWidth x tileHeight` micro-thumbnail per tile in `state` for fast map previews. */
[[nodiscard]] ViceTileMicroAtlas BuildViceTileMicroAtlas(const State& state);

/**
 * @brief Renders a bounded bird's-eye overview of `state`'s active map.
 *
 * Uses full pixel-exact `DocumentImageRenderer::renderMap()` for small maps
 * (`<= 1,024 x 1,024` px) and seamlessly switches to fast micro-thumbnail
 * blitting (`1..maxPixelsPerChar` px per char, capped at `maxOutputDim`) for
 * huge multi-screen maps such as Rambo's `16x238` (`1,024 x 15,232` px) world.
 */
[[nodiscard]] QImage RenderViceMapOverview(
    const State& state,
    int maxPixelsPerChar = 2,
    int maxOutputDim = 2048);

/**
 * @brief Renders a fast aspect-preserving preview thumbnail of a candidate RAM map
 *        directly from `ram64k` using a precomputed `ViceTileMicroAtlas`.
 */
[[nodiscard]] QImage RenderViceMapCandidateThumbnail(
    const ViceTileMicroAtlas& atlas,
    const uint8_t* ram64k,
    uint16_t mapAddress,
    int mapWidth,
    int mapHeight,
    vice::ViceMapLayout layout,
    bool map16BitLE,
    int maxThumbWidth = 144,
    int maxThumbHeight = 108);

} // namespace vchar64
