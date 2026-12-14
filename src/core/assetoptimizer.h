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
 * @file assetoptimizer.h
 * @brief Stateless, lossless asset optimization planner for `vchar64_core`.
 *
 * Provides a 5-stage deterministic dry-run and execution planner
 * (`Unused Tiles -> Duplicate Tiles -> Unused Chars -> Duplicate Chars -> Sort Tiles`)
 * that preserves all project map pixels, per-character colors
 * (`FOREGROUND_COLOR_PER_CHAR_DEF`), 4-bit character materials, 8-bit tile tags,
 * and tile names losslessly under VIC-II Hi-Res, Multicolor, Extended Color,
 * Bitmap Hi-Res, and Bitmap Multicolor hardware rules.
 */

#pragma once

#include <cstdint>
#include <vector>

#include "state.h"

namespace vchar64 {

/** @brief Ordering criterion applied to active tiles in Stage 5 of `planAssetOptimization()`. */
enum class TileSortMode : uint8_t {
    kNone = 0, /**< Preserve existing tile order (no Stage 5 sort). */
    kColorIndex = 1, /**< Ascending Color RAM nibble (`0..15`), grouping Hi-Res (`0..7`) before MC (`8..15`). */
    kPaletteLuminance = 2, /**< Ascending Rec. 709 integer luma via `Palette::getColor()`. */
    kMapUsageDescending = 3, /**< Descending total occurrences across all maps `_maps[0..N-1]`. */
};

/** @brief Configuration flags controlling which optimization stages execute. */
struct AssetOptimizationOptions {
    bool removeUnusedTiles = false; /**< Stage 1: drop tiles never placed in any map `_maps[0..N-1]`. */
    bool removeDuplicateTiles = false; /**< Stage 2: collapse visually identical tiles to lowest index. */
    bool removeUnusedChars = false; /**< Stage 3: strip unreferenced physical glyphs and compact pool. */
    bool removeDuplicateChars = false; /**< Stage 4: merge identical `8x8` physical glyphs. */
    TileSortMode tileSortMode = TileSortMode::kNone; /**< Stage 5: active tile ordering criterion. */
    bool keepIndexZero = true; /**< Pin tile/char index `0` as blank/space sentinel across all stages. */
};

/**
 * @brief Before/after asset metrics and conversion flags reported by `planAssetOptimization()`.
 *
 * Active physical char slots count slots (`0..poolSize - 1`) that are either referenced
 * by active tiles (`_tileTable` or `1x1` maps) or contain at least one non-zero byte,
 * guaranteeing `activeCharsBefore - activeCharsAfter == unusedCharsRemoved + duplicateCharsRemoved`.
 */
struct AssetOptimizationStats {
    int activeCharsBefore = 0; /**< Active physical glyph slots before optimization. */
    int activeCharsAfter = 0; /**< Active physical glyph slots after optimization. */
    int tilesBefore = 0; /**< Tile count before optimization (`>= 1`). */
    int tilesAfter = 0; /**< Tile count after optimization (`>= 1`). */
    int duplicateCharsRemoved = 0; /**< Physical glyph slots reclaimed by Stage 4 deduplication. */
    int unusedCharsRemoved = 0; /**< Active physical glyph slots reclaimed by Stage 3 pruning. */
    int duplicateTilesRemoved = 0; /**< Tiles collapsed by Stage 2 deduplication. */
    int unusedTilesRemoved = 0; /**< Tiles removed by Stage 1 pruning. */
    bool convertedToArbitrary = false; /**< `true` when `TILE_LAYOUT_FORMULA` converted to `TILE_LAYOUT_ARBITRARY`. */
    bool tilesReordered = false; /**< `true` when Stage 5 changed the relative order of surviving tiles. */
    bool changed = false; /**< `true` when any asset buffer, layout, or tile order changed (`false` on no-op). */
};

/** @brief Immutable optimization result pairing the post-optimization snapshot with metrics. */
struct AssetOptimizationPlan {
    State::AssetOptimizationSnapshot afterSnapshot;
    AssetOptimizationStats stats;
};

/**
 * @brief Materializes a row-major `tileCount * W * H` character table from `state` into `newProps`.
 *
 * Clamps `newProps.tileCount` to `[1, State::kMaxArbitraryTiles]`, copies overlapping
 * top-left sub-cells from `state`, and zero-pads any newly exposed cells or tiles.
 *
 * @param state Source document whose current tile composition is sampled.
 * @param newProps Target tile properties specifying `TILE_LAYOUT_ARBITRARY`, dimensions, and tile count.
 * @return Row-major character index table, or empty if `newProps.layoutMode != State::TILE_LAYOUT_ARBITRARY`
 *     or `newProps.size` has non-positive dimensions.
 */
[[nodiscard]] std::vector<uint16_t> materializeArbitraryTileTable(
    const State& state,
    const State::TileProperties& newProps);

/**
 * @brief Computes a lossless asset optimization plan without mutating `state`.
 *
 * Executes up to five deterministic stages (`Unused Tiles -> Duplicate Tiles ->
 * Unused Chars -> Duplicate Chars -> Sort Tiles`), automatically converting
 * `TILE_LAYOUT_FORMULA` to `TILE_LAYOUT_ARBITRARY` whenever ECM banks, overlapping
 * or overflowing interleaved strides, multi-char compaction, or `1x1` `PER_TILE`
 * duplicate color conflicts require per-cell indirection. Stage 4 keys character
 * deduplication on glyph bytes, per-character colors (`FOREGROUND_COLOR_PER_CHAR_DEF`),
 * and 4-bit character materials, while tile stages remap tile tags and tile names
 * alongside surviving tiles.
 *
 * @param state Read-only document model to analyze.
 * @param options Stage toggles, sort criterion, and index-0 pinning policy.
 * @return `AssetOptimizationPlan` containing metrics and a complete `afterSnapshot`
 *     (matching `state` verbatim when `stats.changed == false`).
 */
[[nodiscard]] AssetOptimizationPlan planAssetOptimization(
    const State& state,
    const AssetOptimizationOptions& options);

} // namespace vchar64
