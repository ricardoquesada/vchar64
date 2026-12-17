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

#ifndef VCHAR64_VICE_VICETILESETSCANNER_H_
#define VCHAR64_VICE_VICETILESETSCANNER_H_

// Headless tileset and visual-seam layout scanner for VICE C64/C128 snapshots
// (vchar64_vice).
//
// Provides:
// - Precomputed 256x256 character edge-similarity LUTs (1bpp Hi-Res and 2bpp
//   Multicolor) for O(1) visual pixel-seam scoring.
// - Baseline 6502 code-page classification so RAM scanners stop before code.
// - Screen-anchored 5-stage map discovery (FindMapsMatchingLiveScreen) matching
//   live Screen RAM against 64 KiB RAM across all layouts and 8/16-bit cells.
// - Live-screen 2D block decomposition (HUD-offset-aware, formulaic and
//   RAM-backed interleaved/planar tile tables, plus optional reverse-lookup
//   world map detection).
// - Dormant RAM tile-table discovery coupled with discovered charsets and maps
//   via intra-vs-inter-tile visual seam periodicity and map-edge coherence.
// - Visual tile-seam map layout inference (Row-Major vs Flip-Y vs Col-Major).

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

namespace vchar64::vice {

// Precomputed 256x256 character seam similarity tables for a single 2 KiB
// charset. Entries store similarity in [0, 100], or -1 when both compared
// glyph edges are completely empty (zero).
struct CharsetSeamLuts {
    // vSeam[topChar * 256 + bottomChar]: row 7 of topChar vs row 0 of bottomChar.
    std::array<int8_t, 65536> vSeam { };
    // hSeam[leftChar * 256 + rightChar]: right edge of leftChar vs left edge of rightChar.
    std::array<int8_t, 65536> hSeam { };
    // True when glyph i has at least one non-zero byte.
    std::array<bool, 256> nonEmptyGlyph { };
    bool isMulticolor = false;
};

// Output of live-screen block decomposition: detected tilesets (RAM-backed
// and/or screen-extracted) plus any world maps located by reverse-mapping the
// live screen into tile IDs.
struct LiveScreenTilesetOutput {
    std::vector<TilesetDiscovery> tilesets;
    std::vector<MapDiscovery> reverseLookupMaps;
    bool canceled = false;
};

// Result of visual tile-seam map orientation inference.
struct InferredMapLayout {
    ViceMapLayout layout = ViceMapLayout::kRowMajor;
    bool confident = false;
    double margin = 0.0;
};

// Precomputes 256x256 vertical and horizontal visual pixel-seam LUTs for a
// 2,048-byte charset block.
[[nodiscard]] std::unique_ptr<CharsetSeamLuts> BuildCharsetSeamLuts(
    const uint8_t* charset_2048,
    bool is_multicolor);

// Classifies 256-byte pages containing 6502 code so tile and map scanners stop
// before code regions. Returns `(start_address, 256)` byte ranges, or empty if
// `ram64k` is null.
[[nodiscard]] std::vector<std::pair<int, int>> CollectBaselineCodeRanges(
    const uint8_t* ram64k);

// Searches 64 KiB RAM (`$0400..$FFFF`) for contiguous uncompressed 8-bit or
// 16-bit LE maps (`kRowMajor`, `kRowMajorFlipY`, or `kColumnMajor`) matching
// live 40x25 Screen RAM decoded through `activeConfig`.
//
// Auto-excludes active Screen RAM, Charset, and non-overridden RAM Tile Table
// in addition to `excludeRanges`. Handles sub-tile scroll phases, clipped
// border tiles, color-narrowed tile aliases, ECM masking, and cancellation.
//
// Returns up to `maxCandidates` discoveries ranked by match ratio and span, or
// empty on cancellation, `pictureRipMode`, or non-contiguous/remapped maps.
[[nodiscard]] std::vector<MapDiscovery> FindMapsMatchingLiveScreen(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const ViceRipConfig& activeConfig,
    const std::vector<std::pair<int, int>>& excludeRanges,
    const std::atomic<bool>* cancelFlag = nullptr,
    int maxCandidates = 4);

// Inspects active Screen RAM (40x25) for repeating multi-character blocks
// across HUD vertical offsets (0..4) and dimensions (2x2..4x4), searches RAM
// for matching tile tables, and extracts formulaic or screen-composed tilesets.
//
// `character_mode` selects ECM 64-character budgeting and `& 0x3F` screen
// masking. Set `search_reverse_maps` to false when callers discard
// `reverseLookupMaps` (for example, interactive Pass-B tileset rescans).
[[nodiscard]] LiveScreenTilesetOutput DetectLiveScreenTilesets(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    uint16_t screen_ram_address,
    uint16_t charset_address,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag = nullptr,
    uint8_t character_mode = 0U,
    bool search_reverse_maps = true);

// Scans 64 KiB RAM for dormant multi-character tile tables paired with
// `charset_address` and optional `paired_maps`, ranking candidates by visual
// pixel-seam periodicity, span weight, and map-edge coherence.
[[nodiscard]] std::vector<TilesetDiscovery> DetectDormantTileTables(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag = nullptr,
    int max_candidates = 6);

// Evaluates a 2 KiB charset directly for native VChar64 Formulaic tile
// structure (Linear, Interleaved, and 2D Charset Sheet) using precomputed
// visual pixel-seam LUTs and optional paired dormant maps.
[[nodiscard]] std::vector<TilesetDiscovery> DetectFormulaicCharsets(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    uint8_t character_mode,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::atomic<bool>* cancel_flag = nullptr,
    int max_candidates = 2);

// Evaluates inter-tile visual pixel-seam continuity across non-identical
// adjacent cells in `map_discovery` to infer `kRowMajor`, `kRowMajorFlipY`, or
// `kColumnMajor` for either RAM-backed or Formulaic tilesets.
[[nodiscard]] InferredMapLayout InferMapLayoutByVisualSeams(
    const uint8_t* ram_64k,
    const MapDiscovery& map_discovery,
    const TilesetDiscovery& tileset,
    const CharsetSeamLuts& seam_luts) noexcept;

} // namespace vchar64::vice

#endif // VCHAR64_VICE_VICETILESETSCANNER_H_
