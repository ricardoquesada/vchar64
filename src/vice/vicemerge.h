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

#include "core/result.h"
#include "state.h"
#include "vice/viceripper.h"

namespace vchar64 {

/** @brief Strategy for merging a VICE screen map into an existing project. */
enum class ViceMapMergeMode : uint8_t {
    kAddNewMapTab = 0, /**< Append the ripped map as a new map tab and select it. */
    kReplaceActiveMap = 1, /**< Resize (if needed) and overwrite only the active map. */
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
 * `importCharset -> importTileset -> importMaterials -> importMap -> importVicColors`
 * so tileset geometry updates before map insertion and newly added map tabs receive
 * base VIC colors (rather than editing an older map's `MapColorOverride`).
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
