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

#ifndef VCHAR64_CORE_ASSETOPTIMIZER_H_
#define VCHAR64_CORE_ASSETOPTIMIZER_H_

// Stateless, lossless 5-stage asset optimization planner (Unused Tiles ->
// Duplicate Tiles -> Unused Chars -> Duplicate Chars -> Sort Tiles). Preserves
// map pixels, per-character colors, 4-bit character materials, 8-bit tile tags,
// and tile names losslessly across all VIC-II text and bitmap modes.

#include <cstdint>
#include <vector>

#include "state.h"

namespace vchar64 {

// Ordering criterion applied to active tiles in Stage 5 of
// `planAssetOptimization()`.
enum class TileSortMode : uint8_t {
    // Preserves existing tile order (skips Stage 5 sorting).
    kNone = 0,
    // Ascending Color RAM nibble (0..15), grouping Hi-Res (0..7) before
    // Multicolor (8..15).
    kColorIndex = 1,
    // Ascending Rec. 709 integer luma via `Palette::getColor()`.
    kPaletteLuminance = 2,
    // Descending total occurrences across all maps `_maps[0..N-1]`.
    kMapUsageDescending = 3,
};

// Configuration flags controlling which optimization stages execute.
struct AssetOptimizationOptions {
    // Stage 1: drops tiles never placed in any map `_maps[0..N-1]`.
    bool removeUnusedTiles = false;
    // Stage 2: collapses visually identical tiles to the lowest index.
    bool removeDuplicateTiles = false;
    // Stage 3: strips unreferenced physical glyphs and compacts the pool.
    bool removeUnusedChars = false;
    // Stage 4: merges identical 8x8 physical glyphs.
    bool removeDuplicateChars = false;
    // Stage 5: active tile ordering criterion.
    TileSortMode tileSortMode = TileSortMode::kNone;
    // Pins tile/char index 0 as a blank/space sentinel across all stages.
    bool keepIndexZero = true;
    // When true on multi-bank projects, optimizes every bank independently
    // (never merging tiles or chars across banks). When false, optimizes only
    // the active bank.
    bool optimizeAllBanks = false;
};

// Before/after asset metrics and conversion flags reported by
// `planAssetOptimization()`. Active physical char slots count slots
// `0..poolSize - 1` using a consistent predicate across Formulaic-to-Arbitrary
// transitions (placed 1x1 map/animation references for banks starting in 1x1
// non-ECM Formulaic, or active tile references otherwise, plus char-cycle
// animations, non-zero glyph bytes, and slot 0 when `keepIndexZero` is true),
// ensuring `activeCharsAfter <= activeCharsBefore`. When tile stages do not
// release unreferenced blank glyph references,
// `activeCharsBefore - activeCharsAfter == unusedCharsRemoved + duplicateCharsRemoved`.
struct AssetOptimizationStats {
    // Active physical glyph slots before optimization.
    int activeCharsBefore = 0;
    // Active physical glyph slots after optimization.
    int activeCharsAfter = 0;
    // Tile count before optimization (>= 1).
    int tilesBefore = 0;
    // Tile count after optimization (>= 1).
    int tilesAfter = 0;
    // Physical glyph slots reclaimed by Stage 4 deduplication.
    int duplicateCharsRemoved = 0;
    // Active physical glyph slots reclaimed by Stage 3 pruning.
    int unusedCharsRemoved = 0;
    // Tiles collapsed by Stage 2 deduplication.
    int duplicateTilesRemoved = 0;
    // Tiles removed by Stage 1 pruning.
    int unusedTilesRemoved = 0;
    // True when `TILE_LAYOUT_FORMULA` converted to `TILE_LAYOUT_ARBITRARY`.
    bool convertedToArbitrary = false;
    // True when Stage 5 changed the relative order of surviving tiles.
    bool tilesReordered = false;
    // True when any asset buffer, layout, or tile order changed (false on no-op).
    bool changed = false;
};

// Immutable optimization result pairing the post-optimization snapshot with
// metrics.
struct AssetOptimizationPlan {
    State::AssetOptimizationSnapshot afterSnapshot;
    AssetOptimizationStats stats;
};

// Materializes a row-major `tileCount * W * H` character table from `state`
// into `newProps`. Clamps `newProps.tileCount` to `[1, state.maxAllowedTiles()]`,
// copies overlapping top-left sub-cells from `state`, and zero-pads any newly
// exposed cells or tiles. Returns an empty vector if `newProps.layoutMode` is
// not `State::TILE_LAYOUT_ARBITRARY` or `newProps.size` has non-positive
// dimensions.
[[nodiscard]] std::vector<uint16_t> materializeArbitraryTileTable(
    const State& state,
    const State::TileProperties& newProps);

// Computes a lossless asset optimization plan without mutating `state`.
// Executes up to five deterministic stages (Unused Tiles -> Duplicate Tiles ->
// Unused Chars -> Duplicate Chars -> Sort Tiles), automatically converting
// `TILE_LAYOUT_FORMULA` to `TILE_LAYOUT_ARBITRARY` whenever ECM banks,
// overlapping or overflowing interleaved strides, multi-char compaction, or
// 1x1 per-tile metadata conflicts (colors in `PER_TILE`, tile tags, tile names,
// animations, or terrains) require per-cell indirection. Stage 2 preserves
// tiles with distinct tile names (including named vs unnamed), and Stage 4
// keys character deduplication on glyph bytes, per-character colors
// (`FOREGROUND_COLOR_PER_CHAR_DEF`), and 4-bit character materials, while tile
// stages remap tile tags and tile names alongside surviving tiles. Duplicate
// tile and character deduplication intentionally merges visually identical
// glyphs even when `FontKerningTable` metrics or kerning pairs differ,
// preserving the lower-index survivor's kerning metrics and pairs. Returns an
// `AssetOptimizationPlan` whose `afterSnapshot` matches `state` verbatim when
// `stats.changed` is false.
[[nodiscard]] AssetOptimizationPlan planAssetOptimization(
    const State& state,
    const AssetOptimizationOptions& options);

} // namespace vchar64

#endif // VCHAR64_CORE_ASSETOPTIMIZER_H_
