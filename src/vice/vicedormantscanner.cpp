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

// Visual pixel-seam scanners for dormant RAM tile tables, native Formulaic
// charsets, and map-layout orientation inference (`vchar64_vice`).

#include "vice/vicetilesetscanner.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QSize>

#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"
#include "vice/vicetilesetscanner_internal.h"

namespace {

using ::vchar64::vice::detail::AccumulateSeamSample;
using ::vchar64::vice::detail::BuildExclusionMask;
using ::vchar64::vice::detail::IsCanceled;
using ::vchar64::vice::detail::kRamSizeBytes;
using ::vchar64::vice::detail::OverlapsExcluded;
using ::vchar64::vice::detail::ReadTileCharFromRam;
using ::vchar64::vice::detail::SeamMatch;
using ::vchar64::vice::detail::TileDimensions;

constexpr std::array<TileDimensions, 6> kDormantTileSizes { {
    { 2, 2 },
    { 3, 3 },
    { 4, 4 },
    { 4, 2 },
    { 2, 4 },
    { 8, 8 },
} };

constexpr std::array<TileDimensions, 5> kFormulaicTileSizes { {
    { 2, 2 },
    { 3, 3 },
    { 4, 4 },
    { 4, 2 },
    { 2, 4 },
} };

constexpr std::array<vchar64::vice::ViceTileLayout, 4> kAllTileLayouts {
    vchar64::vice::ViceTileLayout::kInterleavedRowMajor,
    vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY,
    vchar64::vice::ViceTileLayout::kInterleavedColMajor,
    vchar64::vice::ViceTileLayout::kPlanarRowMajor,
};

// Accumulates visual seam similarity and non-empty glyph pair counts for
// formulaic charset periodicity scoring.
struct FormulaicSeamStats {
    SeamMatch match;
    int non_empty_pair_count = 0;
};

// Vertical (Row-Major and Flip-Y) and horizontal inter-tile border seam totals
// sampled across a candidate map.
struct MapBorderSeamSamples {
    SeamMatch row_major_vertical;
    SeamMatch flip_y_vertical;
    SeamMatch horizontal;
};

// Validates `second_char` in `[0, 255]`, updates `stats.non_empty_pair_count`
// when either glyph is non-empty, and accumulates its seam LUT similarity.
inline void AccumulateFormulaicSeamSample(
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    const std::array<int8_t, 65536>& seam_lut,
    int first_char,
    bool first_non_empty,
    int second_char,
    FormulaicSeamStats& stats) noexcept
{
    if (second_char < 0 || second_char >= 256) {
        return;
    }
    if (first_non_empty || seam_luts.nonEmptyGlyph[static_cast<size_t>(second_char)]) {
        ++stats.non_empty_pair_count;
    }
    AccumulateSeamSample(
        seam_lut,
        static_cast<uint8_t>(first_char),
        static_cast<uint8_t>(second_char),
        stats.match);
}

// Computes the character index for visual coordinates `(sub_x, sub_y)` inside
// `tile_index` for either a RAM-backed tile table (`kRamTileTable` /
// `kSeuckBlocks`) or a native Formulaic tileset (`kFormulaicCharset`).
[[nodiscard]] inline uint8_t ReadTilesetChar(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int tile_index,
    int sub_x,
    int sub_y,
    int char_budget = 256) noexcept
{
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        const State::TileProperties tile_properties {
            .size = tileset.tileSize,
            .interleaved = tileset.tileInterleaved,
            .layoutMode = tileset.formulaicLayoutMode,
            .tileCount = 0,
        };
        const int char_index = State::formulaTileCharIndex(tile_properties, tile_index, sub_x, sub_y, char_budget);
        return (char_index >= 0) ? static_cast<uint8_t>(char_index & 0xFF) : uint8_t { 0U };
    }
    return ReadTileCharFromRam(
        ram_64k,
        static_cast<int>(tileset.address),
        tile_index,
        sub_x,
        sub_y,
        tileset.tileSize.width(),
        tileset.tileSize.height(),
        tileset.tileCount,
        tileset.layout);
}

// Evaluates visual seam continuity between the outer edges of two vertically
// adjacent tiles (`top_tile` visually above `bottom_tile`).
[[nodiscard]] SeamMatch TilesetVerticalBorderMatch(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int top_tile,
    int bottom_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    SeamMatch match;
    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
        const uint8_t top_char = ReadTilesetChar(ram_64k, tileset, top_tile, sub_x, tile_height - 1, char_budget);
        const uint8_t bottom_char = ReadTilesetChar(ram_64k, tileset, bottom_tile, sub_x, 0, char_budget);
        AccumulateSeamSample(seam_luts.vSeam, top_char, bottom_char, match);
    }
    return match;
}

// Evaluates visual seam continuity between the outer edges of two horizontally
// adjacent tiles (`left_tile` visually left of `right_tile`).
[[nodiscard]] SeamMatch TilesetHorizontalBorderMatch(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int left_tile,
    int right_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    SeamMatch match;
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        const uint8_t left_char = ReadTilesetChar(ram_64k, tileset, left_tile, tile_width - 1, sub_y, char_budget);
        const uint8_t right_char = ReadTilesetChar(ram_64k, tileset, right_tile, 0, sub_y, char_budget);
        AccumulateSeamSample(seam_luts.hSeam, left_char, right_char, match);
    }
    return match;
}

// Samples non-identical adjacent tile pairs across `map_discovery` (up to ~32
// evenly spaced rows) and returns accumulated Row-Major vertical, Flip-Y
// vertical, and horizontal seam similarities for `tileset`.
[[nodiscard]] MapBorderSeamSamples SampleTilesetMapBorderSeams(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    const vchar64::vice::MapDiscovery& map_discovery,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    MapBorderSeamSamples samples;
    const int map_width = map_discovery.width;
    const int map_height = map_discovery.height;
    const int tile_count = tileset.tileCount;
    if (map_width < 2 || map_height < 2 || tile_count < 2) {
        return samples;
    }
    const int64_t map_start_i64 = static_cast<int64_t>(map_discovery.address);
    const int64_t map_cells = static_cast<int64_t>(map_width) * static_cast<int64_t>(map_height);
    if (map_start_i64 + map_cells > static_cast<int64_t>(kRamSizeBytes)) {
        return samples;
    }
    const int map_start = static_cast<int>(map_discovery.address);

    const int row_step = std::max(1, (map_height - 1) / 32);
    for (int row = 0; row < map_height - 1; row += row_step) {
        for (int col = 0; col < map_width; ++col) {
            const int current_tile = static_cast<int>(ram_64k[map_start + row * map_width + col]);
            const int below_tile = static_cast<int>(ram_64k[map_start + (row + 1) * map_width + col]);
            if (current_tile < tile_count && below_tile < tile_count && current_tile != below_tile) {
                const SeamMatch row_major_match = TilesetVerticalBorderMatch(
                    ram_64k,
                    tileset,
                    current_tile,
                    below_tile,
                    seam_luts,
                    char_budget);
                samples.row_major_vertical.similarity_sum += row_major_match.similarity_sum;
                samples.row_major_vertical.edge_count += row_major_match.edge_count;

                const SeamMatch flip_y_match = TilesetVerticalBorderMatch(
                    ram_64k,
                    tileset,
                    below_tile,
                    current_tile,
                    seam_luts,
                    char_budget);
                samples.flip_y_vertical.similarity_sum += flip_y_match.similarity_sum;
                samples.flip_y_vertical.edge_count += flip_y_match.edge_count;
            }
            if (col + 1 < map_width) {
                const int right_tile = static_cast<int>(ram_64k[map_start + row * map_width + col + 1]);
                if (current_tile < tile_count && right_tile < tile_count && current_tile != right_tile) {
                    const SeamMatch horizontal_match = TilesetHorizontalBorderMatch(
                        ram_64k,
                        tileset,
                        current_tile,
                        right_tile,
                        seam_luts,
                        char_budget);
                    samples.horizontal.similarity_sum += horizontal_match.similarity_sum;
                    samples.horizontal.edge_count += horizontal_match.edge_count;
                }
            }
        }
    }
    return samples;
}

// Samples non-identical adjacent tile pairs on `map_discovery` to score how
// smoothly a Formulaic tileset joins across map boundaries. Returns [0.0, 1.0].
[[nodiscard]] double ScoreFormulaicMapCoherence(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    const vchar64::vice::MapDiscovery& map_discovery,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const MapBorderSeamSamples samples = SampleTilesetMapBorderSeams(
        ram_64k,
        tileset,
        map_discovery,
        seam_luts,
        char_budget);
    constexpr int kMinEdgeSamples = 8;
    if (samples.row_major_vertical.edge_count < kMinEdgeSamples
        && samples.horizontal.edge_count < kMinEdgeSamples) {
        return 0.0;
    }
    const double row_major_average = (samples.row_major_vertical.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.row_major_vertical.similarity_sum)
              / (100.0 * static_cast<double>(samples.row_major_vertical.edge_count)))
        : 0.0;
    const double flip_y_average = (samples.flip_y_vertical.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.flip_y_vertical.similarity_sum)
              / (100.0 * static_cast<double>(samples.flip_y_vertical.edge_count)))
        : 0.0;
    const double horizontal_average = (samples.horizontal.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.horizontal.similarity_sum)
              / (100.0 * static_cast<double>(samples.horizontal.edge_count)))
        : 0.0;
    const double best_vertical = std::max(row_major_average, flip_y_average);
    return (samples.horizontal.edge_count >= kMinEdgeSamples
               && samples.row_major_vertical.edge_count >= kMinEdgeSamples)
        ? (0.60 * best_vertical + 0.40 * horizontal_average)
        : std::max(best_vertical, horizontal_average);
}

// Samples non-identical adjacent tile pairs on `map_discovery` to score how
// smoothly a candidate RAM tile table joins across map boundaries. Returns a
// score in [0.0, 1.0].
[[nodiscard]] double ScoreTileTableMapCoherence(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    const vchar64::vice::MapDiscovery& map_discovery,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const MapBorderSeamSamples samples = SampleTilesetMapBorderSeams(
        ram_64k,
        tileset,
        map_discovery,
        seam_luts);
    constexpr int kMinEdgeSamples = 16;
    const double row_major_average = (samples.row_major_vertical.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.row_major_vertical.similarity_sum)
              / (100.0 * static_cast<double>(samples.row_major_vertical.edge_count)))
        : 0.0;
    const double flip_y_average = (samples.flip_y_vertical.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.flip_y_vertical.similarity_sum)
              / (100.0 * static_cast<double>(samples.flip_y_vertical.edge_count)))
        : 0.0;
    const double horizontal_average = (samples.horizontal.edge_count >= kMinEdgeSamples)
        ? (static_cast<double>(samples.horizontal.similarity_sum)
              / (100.0 * static_cast<double>(samples.horizontal.edge_count)))
        : 0.0;
    const double best_vertical = std::max(row_major_average, flip_y_average);
    if (best_vertical <= 0.0 && horizontal_average <= 0.0) {
        return 0.0;
    }
    return 0.55 * best_vertical + 0.45 * horizontal_average;
}

// Returns the byte length occupied by a RAM tile table discovery.
[[nodiscard]] int TilesetByteLength(const vchar64::vice::TilesetDiscovery& discovery) noexcept
{
    return std::max(1, discovery.tileCount)
        * std::max(1, discovery.tileSize.width())
        * std::max(1, discovery.tileSize.height());
}

// Computes the exact maximum byte value observed inside an 8-bit map
// candidate's RAM footprint. Returns 0 for 16-bit LE maps.
[[nodiscard]] int ObservedMaxTileInMap(
    const uint8_t* ram_64k,
    const vchar64::vice::MapDiscovery& map_discovery) noexcept
{
    if (map_discovery.is16BitLE) {
        return 0;
    }
    const int cells = std::max(1, map_discovery.width) * std::max(1, map_discovery.height);
    const int start = static_cast<int>(map_discovery.address);
    const int end = std::min(kRamSizeBytes, start + cells);
    int max_tile = 0;
    for (int address = start; address < end; ++address) {
        max_tile = std::max(max_tile, static_cast<int>(ram_64k[address]));
    }
    return max_tile;
}

// Target `(tile_count, paired_map)` pair evaluated during dormant tile-table scanning.
struct CountHypothesis {
    int tile_count = 64;
    const vchar64::vice::MapDiscovery* paired_map = nullptr;
};

// Output of evaluating one candidate dormant RAM tile table window.
struct EvaluatedDormantTable {
    vchar64::vice::TilesetDiscovery discovery;
    bool valid = false;
};

// Evaluates a single candidate RAM tile table window `[address, address +
// tile_count * tile_width * tile_height)` using precomputed visual pixel-seam
// LUTs and optional paired map-edge coherence. Callers pre-validate non-empty
// glyph coverage (`>= 0.70`) and distinct character diversity (`>= 12`) once
// per `(address, table_bytes)` window before iterating tile layouts. Returns
// `valid == false` when vertical seam periodicity gates fail.
[[nodiscard]] EvaluatedDormantTable EvaluateDormantTileWindow(
    const uint8_t* ram_64k,
    int address,
    uint16_t charset_address,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout layout,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    const vchar64::vice::MapDiscovery* paired_map) noexcept
{
    EvaluatedDormantTable result;
    const int tile_area = tile_width * tile_height;
    const int table_bytes = tile_count * tile_area;
    if (address < 0 || table_bytes < 64 || (address + table_bytes) > kRamSizeBytes) {
        return result;
    }

    // Sample up to 64 tiles for vertical intra-vs-inter-tile seam periodicity
    // and horizontal intra-tile seam continuity.
    const int sample_tiles = std::min(tile_count, 64);
    SeamMatch vertical_intra;
    SeamMatch vertical_inter;
    SeamMatch horizontal_intra;

    for (int tile_index = 0; tile_index < sample_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const uint8_t current_char = ReadTileCharFromRam(
                    ram_64k,
                    address,
                    tile_index,
                    sub_x,
                    sub_y,
                    tile_width,
                    tile_height,
                    tile_count,
                    layout);

                if (sub_y + 1 < tile_height) {
                    const uint8_t below_char = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        tile_index,
                        sub_x,
                        sub_y + 1,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    AccumulateSeamSample(seam_luts.vSeam, current_char, below_char, vertical_intra);
                } else if (tile_index + 1 < sample_tiles) {
                    const uint8_t next_tile_top = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        tile_index + 1,
                        sub_x,
                        0,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    AccumulateSeamSample(seam_luts.vSeam, current_char, next_tile_top, vertical_inter);
                }

                if (sub_x + 1 < tile_width) {
                    const uint8_t right_char = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        tile_index,
                        sub_x + 1,
                        sub_y,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    AccumulateSeamSample(seam_luts.hSeam, current_char, right_char, horizontal_intra);
                }
            }
        }
    }

    if (vertical_intra.edge_count < 16 || vertical_inter.edge_count < 8) {
        return result;
    }

    const double vertical_intra_mean = static_cast<double>(vertical_intra.similarity_sum)
        / (100.0 * static_cast<double>(vertical_intra.edge_count));
    const double vertical_inter_mean = static_cast<double>(vertical_inter.similarity_sum)
        / (100.0 * static_cast<double>(vertical_inter.edge_count));
    const double vertical_gap = vertical_intra_mean - vertical_inter_mean;
    const double horizontal_intra_mean = (horizontal_intra.edge_count >= 16)
        ? (static_cast<double>(horizontal_intra.similarity_sum)
              / (100.0 * static_cast<double>(horizontal_intra.edge_count)))
        : 0.0;

    if (vertical_intra_mean < 0.44 || vertical_gap < 0.020) {
        return result;
    }

    result.discovery.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
    result.discovery.address = static_cast<uint16_t>(address);
    result.discovery.charsetAddress = charset_address;
    result.discovery.tileSize = QSize(tile_width, tile_height);
    result.discovery.tileCount = tile_count;
    result.discovery.layout = layout;

    double map_coherence = 0.0;
    if (paired_map != nullptr) {
        map_coherence = ScoreTileTableMapCoherence(ram_64k, result.discovery, *paired_map, seam_luts);
    }

    const double size_weight = std::log2(static_cast<double>(std::max(64, table_bytes))) / 12.0;
    const bool touches_ram_top = (address + table_bytes) == kRamSizeBytes;
    const bool page_aligned = (address & 0xFF) == 0;
    const double boundary_bonus = (touches_ram_top ? 0.08 : 0.0) + (page_aligned ? 0.03 : 0.0);

    const double score = size_weight
        * (0.45 * vertical_intra_mean + 1.40 * vertical_gap + 0.30 * horizontal_intra_mean
            + 0.90 * map_coherence + boundary_bonus);

    result.valid = true;
    result.discovery.score = score;
    result.discovery.seamGap = vertical_gap;
    result.discovery.mapCoherence = map_coherence;
    return result;
}

// Candidate native Formulaic layout mode and character stride for a charset.
struct FormulaicHypothesis {
    State::TileLayoutMode layout = State::TILE_LAYOUT_FORMULA;
    int stride = 1;
};

// Appends `(layout, stride)` to `hypotheses` if no identical entry is present.
void AppendUniqueFormulaicHypothesis(
    std::vector<FormulaicHypothesis>& hypotheses,
    State::TileLayoutMode layout,
    int stride)
{
    for (const FormulaicHypothesis& existing : hypotheses) {
        if (existing.layout == layout && existing.stride == stride) {
            return;
        }
    }
    hypotheses.push_back(FormulaicHypothesis { layout, stride });
}

// Builds deduplicated `(layout, stride)` hypotheses for `DetectFormulaicCharsets`:
// Linear (`stride = 1`), 2D Charset Sheet (`row_stride = 16, 32`), canonical
// Interleaved strides (`max_interleaved, 64, 32, 16`), and strides inferred
// from up to 4 paired 8-bit maps.
[[nodiscard]] std::vector<FormulaicHypothesis> BuildFormulaicHypotheses(
    const uint8_t* ram_64k,
    int tile_width,
    int tile_height,
    uint8_t character_mode,
    int char_budget,
    const std::vector<vchar64::vice::MapDiscovery>& paired_maps)
{
    std::vector<FormulaicHypothesis> hypotheses;
    AppendUniqueFormulaicHypothesis(hypotheses, State::TILE_LAYOUT_FORMULA, 1);

    for (const int row_stride : { 16, 32 }) {
        if (row_stride >= tile_width
            && row_stride <= char_budget
            && (char_budget / row_stride) >= tile_height) {
            AppendUniqueFormulaicHypothesis(hypotheses, State::TILE_LAYOUT_FORMULA_SHEET, row_stride);
        }
    }

    const int max_interleaved = vchar64::vice::FormulaicMaxInterleaved(
        QSize(tile_width, tile_height),
        character_mode,
        State::TILE_LAYOUT_FORMULA);
    for (const int stride : { max_interleaved, 64, 32, 16 }) {
        if (stride >= 2 && stride <= max_interleaved) {
            AppendUniqueFormulaicHypothesis(hypotheses, State::TILE_LAYOUT_FORMULA, stride);
        }
    }

    for (size_t map_index = 0U; map_index < std::min<size_t>(paired_maps.size(), 4U); ++map_index) {
        if (paired_maps[map_index].is16BitLE) {
            continue;
        }
        const int observed_stride = ObservedMaxTileInMap(ram_64k, paired_maps[map_index]) + 1;
        if (observed_stride >= 2 && observed_stride <= max_interleaved) {
            AppendUniqueFormulaicHypothesis(hypotheses, State::TILE_LAYOUT_FORMULA, observed_stride);
        }
    }
    return hypotheses;
}

// Computes the intra-vs-inter seam gap for one axis, incorporating the
// framed-tile fallback and same-offset cross-tile baseline. Returns
// `std::nullopt` when insufficient inter-tile seam evidence exists.
[[nodiscard]] std::optional<double> ComputeFormulaicAxisSeamGap(
    double intra_mean,
    const FormulaicSeamStats& intra_stats,
    const FormulaicSeamStats& inter_stats,
    const SeamMatch& cross_match) noexcept
{
    const double intra_active = static_cast<double>(intra_stats.match.edge_count)
        / static_cast<double>(std::max(1, intra_stats.non_empty_pair_count));
    const double inter_active = static_cast<double>(inter_stats.match.edge_count)
        / static_cast<double>(std::max(1, inter_stats.non_empty_pair_count));

    double gap = 0.0;
    if (inter_stats.match.edge_count >= 8) {
        const double inter_mean = static_cast<double>(inter_stats.match.similarity_sum)
            / (100.0 * static_cast<double>(inter_stats.match.edge_count));
        gap = intra_mean - inter_mean;
    } else if (inter_stats.non_empty_pair_count >= 8
        && intra_active >= 0.45
        && inter_active <= 0.15) {
        // Framed tiles with solid interior seams and blank outer borders.
        gap = 0.25 * (intra_active - inter_active) * intra_mean;
    } else {
        return std::nullopt;
    }

    if (cross_match.edge_count >= 8) {
        // Same-offset cross-tile baseline cancels global polarity halves
        // (e.g., C64 ROM 0..127 normal vs 128..255 reverse-video chars).
        const double cross_mean = static_cast<double>(cross_match.similarity_sum)
            / (100.0 * static_cast<double>(cross_match.edge_count));
        gap = std::min(gap, intra_mean - cross_mean);
    }
    return gap;
}

// Evaluates a single Formulaic `(tile_width, tile_height, layout, stride)`
// hypothesis against `seam_luts` and optional `paired_maps`. Returns a scored
// `TilesetDiscovery` on acceptance, or `std::nullopt` on gate rejection.
[[nodiscard]] std::optional<vchar64::vice::TilesetDiscovery> EvaluateFormulaicHypothesis(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    int tile_width,
    int tile_height,
    int char_budget,
    const FormulaicHypothesis& hypothesis,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    const std::vector<vchar64::vice::MapDiscovery>& paired_maps)
{
    const State::TileProperties tile_properties {
        .size = QSize(tile_width, tile_height),
        .interleaved = hypothesis.stride,
        .layoutMode = hypothesis.layout,
        .tileCount = 0,
    };
    const int tile_count = State::formulaMaxTiles(tile_properties, char_budget);
    const int sample_tiles = std::min(
        tile_count,
        (hypothesis.layout == State::TILE_LAYOUT_FORMULA && hypothesis.stride > 1)
            ? hypothesis.stride
            : tile_count);
    if (sample_tiles < 6) {
        return std::nullopt;
    }

    int active_tiles = 0;
    FormulaicSeamStats vertical_intra;
    FormulaicSeamStats vertical_inter;
    SeamMatch vertical_cross;
    FormulaicSeamStats horizontal_intra;
    FormulaicSeamStats horizontal_inter;
    SeamMatch horizontal_cross;

    const int tiles_per_row = (hypothesis.layout == State::TILE_LAYOUT_FORMULA_SHEET)
        ? std::max(1, hypothesis.stride / tile_width)
        : 1;

    for (int tile_index = 0; tile_index < sample_tiles; ++tile_index) {
        int non_empty_in_tile = 0;
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int char_index = State::formulaTileCharIndex(tile_properties, tile_index, sub_x, sub_y, char_budget);
                if (char_index < 0 || char_index >= 256) {
                    continue;
                }
                const bool char_non_empty = seam_luts.nonEmptyGlyph[static_cast<size_t>(char_index)];
                if (char_non_empty) {
                    ++non_empty_in_tile;
                }

                if (sub_y + 1 < tile_height) {
                    const int below_char = State::formulaTileCharIndex(
                        tile_properties,
                        tile_index,
                        sub_x,
                        sub_y + 1,
                        char_budget);
                    AccumulateFormulaicSeamSample(
                        seam_luts,
                        seam_luts.vSeam,
                        char_index,
                        char_non_empty,
                        below_char,
                        vertical_intra);
                    if (tile_index + 1 < sample_tiles) {
                        const int cross_below = State::formulaTileCharIndex(
                            tile_properties,
                            tile_index + 1,
                            sub_x,
                            sub_y + 1,
                            char_budget);
                        if (cross_below >= 0 && cross_below < 256) {
                            AccumulateSeamSample(
                                seam_luts.vSeam,
                                static_cast<uint8_t>(char_index),
                                static_cast<uint8_t>(cross_below),
                                vertical_cross);
                        }
                    }
                } else {
                    const int next_vertical_tile = (hypothesis.layout == State::TILE_LAYOUT_FORMULA_SHEET)
                        ? (tile_index + tiles_per_row)
                        : (tile_index + 1);
                    if (next_vertical_tile < sample_tiles) {
                        const int next_top = State::formulaTileCharIndex(
                            tile_properties,
                            next_vertical_tile,
                            sub_x,
                            0,
                            char_budget);
                        AccumulateFormulaicSeamSample(
                            seam_luts,
                            seam_luts.vSeam,
                            char_index,
                            char_non_empty,
                            next_top,
                            vertical_inter);
                    }
                }

                if (sub_x + 1 < tile_width) {
                    const int right_char = State::formulaTileCharIndex(
                        tile_properties,
                        tile_index,
                        sub_x + 1,
                        sub_y,
                        char_budget);
                    AccumulateFormulaicSeamSample(
                        seam_luts,
                        seam_luts.hSeam,
                        char_index,
                        char_non_empty,
                        right_char,
                        horizontal_intra);
                    if (tile_index + 1 < sample_tiles) {
                        const int cross_right = State::formulaTileCharIndex(
                            tile_properties,
                            tile_index + 1,
                            sub_x + 1,
                            sub_y,
                            char_budget);
                        if (cross_right >= 0 && cross_right < 256) {
                            AccumulateSeamSample(
                                seam_luts.hSeam,
                                static_cast<uint8_t>(char_index),
                                static_cast<uint8_t>(cross_right),
                                horizontal_cross);
                        }
                    }
                } else if (tile_index + 1 < sample_tiles) {
                    const int next_left = State::formulaTileCharIndex(
                        tile_properties,
                        tile_index + 1,
                        0,
                        sub_y,
                        char_budget);
                    AccumulateFormulaicSeamSample(
                        seam_luts,
                        seam_luts.hSeam,
                        char_index,
                        char_non_empty,
                        next_left,
                        horizontal_inter);
                }
            }
        }
        if (non_empty_in_tile >= 2) {
            ++active_tiles;
        }
    }

    if (active_tiles < 6
        || vertical_intra.match.edge_count < 16
        || horizontal_intra.match.edge_count < 16) {
        return std::nullopt;
    }

    const double vertical_intra_mean = static_cast<double>(vertical_intra.match.similarity_sum)
        / (100.0 * static_cast<double>(vertical_intra.match.edge_count));
    const double horizontal_intra_mean = static_cast<double>(horizontal_intra.match.similarity_sum)
        / (100.0 * static_cast<double>(horizontal_intra.match.edge_count));

    const std::optional<double> vertical_gap = ComputeFormulaicAxisSeamGap(
        vertical_intra_mean,
        vertical_intra,
        vertical_inter,
        vertical_cross);
    if (!vertical_gap.has_value()) {
        return std::nullopt;
    }
    const std::optional<double> horizontal_gap = ComputeFormulaicAxisSeamGap(
        horizontal_intra_mean,
        horizontal_intra,
        horizontal_inter,
        horizontal_cross);
    if (!horizontal_gap.has_value()) {
        return std::nullopt;
    }

    if (vertical_intra_mean < 0.50 || *vertical_gap < 0.050) {
        return std::nullopt;
    }

    vchar64::vice::TilesetDiscovery candidate;
    candidate.sourceKind = vchar64::vice::TilesetSourceKind::kFormulaicCharset;
    candidate.address = charset_address;
    candidate.charsetAddress = charset_address;
    candidate.tileSize = QSize(tile_width, tile_height);
    candidate.tileCount = tile_count;
    candidate.layout = vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
    candidate.formulaicLayoutMode = hypothesis.layout;
    candidate.tileInterleaved = hypothesis.stride;
    candidate.isFormulaic = true;
    candidate.seamGap = 0.60 * (*vertical_gap) + 0.40 * (*horizontal_gap);

    double best_map_coherence = 0.0;
    for (const vchar64::vice::MapDiscovery& paired_map : paired_maps) {
        if (paired_map.is16BitLE) {
            continue;
        }
        if (paired_map.maxTileIndexUsed < tile_count && paired_map.byteLength >= 64) {
            best_map_coherence = std::max(
                best_map_coherence,
                ScoreFormulaicMapCoherence(ram_64k, candidate, paired_map, seam_luts, char_budget));
        }
    }
    candidate.mapCoherence = best_map_coherence;

    const bool passes_horizontal_gate = (horizontal_intra_mean >= 0.45 && *horizontal_gap >= 0.040);
    const bool passes_map_gate = (best_map_coherence >= 0.48);
    if (!passes_horizontal_gate && !passes_map_gate) {
        return std::nullopt;
    }

    // Prefer compact tile dimensions (2x2 over 4x4) and canonical 16-col sheets on ties.
    const int tile_area = tile_width * tile_height;
    const double compact_bonus = (tile_area <= 4) ? 0.05 : 0.0;
    const double sheet16_bonus = (hypothesis.layout == State::TILE_LAYOUT_FORMULA_SHEET
                                     && hypothesis.stride == 16)
        ? 0.02
        : 0.0;
    candidate.score = 0.34 * vertical_intra_mean
        + 0.24 * horizontal_intra_mean
        + 0.50 * std::max(0.0, *vertical_gap)
        + 0.35 * std::max(0.0, *horizontal_gap)
        + 0.28 * best_map_coherence
        + compact_bonus
        + sheet16_bonus;
    return candidate;
}

} // namespace

namespace vchar64::vice {

std::vector<TilesetDiscovery> DetectDormantTileTables(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    std::vector<TilesetDiscovery> results;
    if (ram_64k == nullptr || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return results;
    }

    const std::vector<uint8_t> excluded = BuildExclusionMask(exclude_ranges);
    // Heap-allocated 65,537-entry prefix sum so glyph coverage evaluates in
    // O(1) per window without consuming QThreadPool worker stack.
    std::vector<int> non_empty_prefix(static_cast<size_t>(kRamSizeBytes) + 1U, 0);
    for (int byte_offset = 0; byte_offset < kRamSizeBytes; ++byte_offset) {
        non_empty_prefix[static_cast<size_t>(byte_offset + 1)]
            = non_empty_prefix[static_cast<size_t>(byte_offset)]
            + (seam_luts.nonEmptyGlyph[ram_64k[byte_offset]] ? 1 : 0);
    }

    // Build deduplicated target (tile_count, paired_map) pairs.
    std::vector<CountHypothesis> count_hypotheses;
    for (size_t map_index = 0U; map_index < std::min<size_t>(paired_maps.size(), 4U); ++map_index) {
        const MapDiscovery& map_discovery = paired_maps[map_index];
        if (map_discovery.is16BitLE) {
            continue;
        }
        const int observed_max = ObservedMaxTileInMap(ram_64k, map_discovery);
        const int exact_count = std::clamp(observed_max + 1, 8, 256);
        bool exists = false;
        for (const CountHypothesis& hypothesis : count_hypotheses) {
            if (hypothesis.tile_count == exact_count) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            count_hypotheses.push_back(CountHypothesis { exact_count, &map_discovery });
        }
    }
    if (count_hypotheses.empty()) {
        count_hypotheses.push_back(CountHypothesis { 64, nullptr });
        count_hypotheses.push_back(CountHypothesis { 32, nullptr });
        count_hypotheses.push_back(CountHypothesis { 128, nullptr });
    }

    std::vector<TilesetDiscovery> raw_candidates;
    raw_candidates.reserve(64U);

    // Scan 256-byte aligned RAM pages ($0800..$FF00) for dormant tile tables.
    for (int address = 0x0800; address < kRamSizeBytes; address += 256) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        if (excluded[static_cast<size_t>(address)] != 0U) {
            continue;
        }

        for (const CountHypothesis& hypothesis : count_hypotheses) {
            const int paired_start = (hypothesis.paired_map != nullptr)
                ? static_cast<int>(hypothesis.paired_map->address)
                : -1;
            const int paired_end = (hypothesis.paired_map != nullptr)
                ? (paired_start + std::max(1, hypothesis.paired_map->byteLength))
                : -1;

            for (const TileDimensions& tile_dimensions : kDormantTileSizes) {
                const int tile_width = tile_dimensions.width;
                const int tile_height = tile_dimensions.height;
                const int table_bytes = hypothesis.tile_count * tile_width * tile_height;
                if (table_bytes < 64 || address + table_bytes > kRamSizeBytes || table_bytes > 16384) {
                    continue;
                }
                if (paired_start >= 0 && address < paired_end && (address + table_bytes) > paired_start) {
                    continue;
                }
                const int non_empty_bytes = non_empty_prefix[static_cast<size_t>(address + table_bytes)]
                    - non_empty_prefix[static_cast<size_t>(address)];
                const double coverage = static_cast<double>(non_empty_bytes) / static_cast<double>(table_bytes);
                if (coverage < 0.70) {
                    continue;
                }
                if (OverlapsExcluded(excluded, address, table_bytes)) {
                    continue;
                }
                std::array<uint8_t, 256> seen_chars { };
                int distinct_chars = 0;
                for (int offset = 0; offset < table_bytes; ++offset) {
                    const uint8_t char_index = ram_64k[address + offset];
                    if (seen_chars[char_index] == 0U) {
                        seen_chars[char_index] = 1U;
                        ++distinct_chars;
                        if (distinct_chars >= 12) {
                            break;
                        }
                    }
                }
                if (distinct_chars < 12) {
                    continue;
                }

                for (const ViceTileLayout layout : kAllTileLayouts) {
                    if (layout == ViceTileLayout::kPlanarRowMajor && (tile_width * tile_height) > 16) {
                        continue;
                    }
                    const EvaluatedDormantTable evaluated = EvaluateDormantTileWindow(
                        ram_64k,
                        address,
                        charset_address,
                        tile_width,
                        tile_height,
                        hypothesis.tile_count,
                        layout,
                        seam_luts,
                        hypothesis.paired_map);
                    if (evaluated.valid) {
                        raw_candidates.push_back(evaluated.discovery);
                    }
                }
            }
        }
    }

    std::sort(
        raw_candidates.begin(),
        raw_candidates.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return lhs.address < rhs.address;
        });

    // Non-maximum suppression across overlapping RAM regions so sub-slices
    // inside a winning tile table do not crowd out distinct candidates.
    for (const TilesetDiscovery& candidate : raw_candidates) {
        const int candidate_start = static_cast<int>(candidate.address);
        const int candidate_end = candidate_start + TilesetByteLength(candidate);
        bool overlaps_winner = false;
        for (const TilesetDiscovery& accepted : results) {
            const int accepted_start = static_cast<int>(accepted.address);
            const int accepted_end = accepted_start + TilesetByteLength(accepted);
            if (candidate_start < accepted_end && candidate_end > accepted_start) {
                overlaps_winner = true;
                break;
            }
        }
        if (!overlaps_winner) {
            results.push_back(candidate);
            if (static_cast<int>(results.size()) >= max_candidates) {
                break;
            }
        }
    }

    return results;
}

std::vector<TilesetDiscovery> DetectFormulaicCharsets(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    uint8_t character_mode,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    std::vector<TilesetDiscovery> results;
    if (ram_64k == nullptr || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return results;
    }

    const int char_budget = FormulaicCharBudget(character_mode);
    std::vector<TilesetDiscovery> raw_candidates;
    for (const TileDimensions& tile_dimensions : kFormulaicTileSizes) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const int tile_width = tile_dimensions.width;
        const int tile_height = tile_dimensions.height;
        if (tile_width * tile_height > char_budget) {
            continue;
        }

        const std::vector<FormulaicHypothesis> hypotheses = BuildFormulaicHypotheses(
            ram_64k,
            tile_width,
            tile_height,
            character_mode,
            char_budget,
            paired_maps);
        for (const FormulaicHypothesis& hypothesis : hypotheses) {
            std::optional<TilesetDiscovery> candidate = EvaluateFormulaicHypothesis(
                ram_64k,
                charset_address,
                tile_width,
                tile_height,
                char_budget,
                hypothesis,
                seam_luts,
                paired_maps);
            if (candidate.has_value()) {
                raw_candidates.push_back(std::move(*candidate));
            }
        }
    }

    std::sort(
        raw_candidates.begin(),
        raw_candidates.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return (lhs.tileSize.width() * lhs.tileSize.height()) < (rhs.tileSize.width() * rhs.tileSize.height());
        });

    for (TilesetDiscovery& candidate : raw_candidates) {
        results.push_back(std::move(candidate));
        if (static_cast<int>(results.size()) >= max_candidates) {
            break;
        }
    }
    return results;
}

InferredMapLayout InferMapLayoutByVisualSeams(
    const uint8_t* ram_64k,
    const MapDiscovery& map_discovery,
    const TilesetDiscovery& tileset,
    const CharsetSeamLuts& seam_luts) noexcept
{
    InferredMapLayout result;
    if (ram_64k == nullptr
        || map_discovery.is16BitLE
        || (tileset.sourceKind != TilesetSourceKind::kRamTileTable
            && tileset.sourceKind != TilesetSourceKind::kSeuckBlocks
            && tileset.sourceKind != TilesetSourceKind::kFormulaicCharset)) {
        return result;
    }
    const int map_width = map_discovery.width;
    const int map_height = map_discovery.height;
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    const int tile_count = tileset.tileCount;
    const int64_t map_start_i64 = static_cast<int64_t>(map_discovery.address);
    const int64_t map_cells = static_cast<int64_t>(map_width) * static_cast<int64_t>(map_height);
    if (map_width < 2 || map_height < 2 || tile_width < 1 || tile_height < 1 || tile_count < 2
        || map_start_i64 + map_cells > static_cast<int64_t>(kRamSizeBytes)) {
        return result;
    }
    const int map_start = static_cast<int>(map_discovery.address);

    const int row_step = std::max(1, (map_height - 1) / 48);

    SeamMatch row_major_seam;
    SeamMatch flip_y_seam;

    for (int row = 0; row < map_height - 1; row += row_step) {
        for (int col = 0; col < map_width; ++col) {
            const int current_tile = static_cast<int>(ram_64k[map_start + row * map_width + col]);
            const int below_tile = static_cast<int>(ram_64k[map_start + (row + 1) * map_width + col]);
            if (current_tile >= tile_count || below_tile >= tile_count || current_tile == below_tile) {
                continue;
            }
            const SeamMatch row_major_match = TilesetVerticalBorderMatch(ram_64k, tileset, current_tile, below_tile, seam_luts);
            row_major_seam.similarity_sum += row_major_match.similarity_sum;
            row_major_seam.edge_count += row_major_match.edge_count;

            const SeamMatch flip_y_match = TilesetVerticalBorderMatch(ram_64k, tileset, below_tile, current_tile, seam_luts);
            flip_y_seam.similarity_sum += flip_y_match.similarity_sum;
            flip_y_seam.edge_count += flip_y_match.edge_count;
        }
    }

    // Also evaluate Column-Major vertical + horizontal seam score.
    SeamMatch column_major_seam;
    const int col_step = std::max(1, (map_width - 1) / 48);
    for (int col = 0; col < map_width - 1; col += col_step) {
        for (int row = 0; row < map_height - 1; row += row_step) {
            const int current_tile = static_cast<int>(ram_64k[map_start + col * map_height + row]);
            const int below_tile = static_cast<int>(ram_64k[map_start + col * map_height + row + 1]);
            const int right_tile = static_cast<int>(ram_64k[map_start + (col + 1) * map_height + row]);
            if (current_tile < tile_count && below_tile < tile_count && current_tile != below_tile) {
                const SeamMatch vertical_match = TilesetVerticalBorderMatch(ram_64k, tileset, current_tile, below_tile, seam_luts);
                column_major_seam.similarity_sum += vertical_match.similarity_sum;
                column_major_seam.edge_count += vertical_match.edge_count;
            }
            if (current_tile < tile_count && right_tile < tile_count && current_tile != right_tile) {
                const SeamMatch horizontal_match = TilesetHorizontalBorderMatch(ram_64k, tileset, current_tile, right_tile, seam_luts);
                column_major_seam.similarity_sum += horizontal_match.similarity_sum;
                column_major_seam.edge_count += horizontal_match.edge_count;
            }
        }
    }

    if (row_major_seam.edge_count < 24 || flip_y_seam.edge_count < 24) {
        return result;
    }

    const double row_major_score = static_cast<double>(row_major_seam.similarity_sum)
        / (100.0 * static_cast<double>(row_major_seam.edge_count));
    const double flip_y_score = static_cast<double>(flip_y_seam.similarity_sum)
        / (100.0 * static_cast<double>(flip_y_seam.edge_count));
    const double column_major_score = (column_major_seam.edge_count >= 24)
        ? (static_cast<double>(column_major_seam.similarity_sum)
              / (100.0 * static_cast<double>(column_major_seam.edge_count)))
        : 0.0;

    // Require a clear margin (> 0.008) to override default Row-Major.
    if (flip_y_score > row_major_score + 0.008 && flip_y_score >= column_major_score) {
        result.layout = ViceMapLayout::kRowMajorFlipY;
        result.confident = true;
        result.margin = flip_y_score - std::max(row_major_score, column_major_score);
    } else if (column_major_score > std::max(row_major_score, flip_y_score) + 0.030) {
        result.layout = ViceMapLayout::kColumnMajor;
        result.confident = true;
        result.margin = column_major_score - std::max(row_major_score, flip_y_score);
    } else if (row_major_score > flip_y_score + 0.008 && row_major_score >= column_major_score) {
        result.layout = ViceMapLayout::kRowMajor;
        result.confident = true;
        result.margin = row_major_score - std::max(flip_y_score, column_major_score);
    }

    return result;
}

} // namespace vchar64::vice
