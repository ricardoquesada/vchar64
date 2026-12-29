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

#include "core/fontkerning.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <utility>
#include <vector>

#include <QList>
#include <QSize>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

#include "state.h"
#include "utils.h"

namespace {

constexpr char32_t kMaxUnicodeScalar = 0x10FFFFU;
constexpr char32_t kSurrogateMin = 0xD800U;
constexpr char32_t kSurrogateMax = 0xDFFFU;
constexpr int kCharPixelDimension = 8;
constexpr int kMaxBinaryGlyphCount = 65535;
constexpr uint8_t kBinaryFlagIndexWidth16 = 0x01U;
constexpr uint8_t kBinaryFlagMetricWidth16 = 0x02U;

// Rounds a non-negative pixel distance up to the nearest multiple of 8.
[[nodiscard]] constexpr int RoundUpToEightPx(int value_px) noexcept
{
    if (value_px <= 0) {
        return 0;
    }
    return ((value_px + kCharPixelDimension - 1) / kCharPixelDimension) * kCharPixelDimension;
}

// Rounds a non-negative pixel distance to the nearest multiple of 8 (ties round up).
[[nodiscard]] constexpr int RoundNearestEightPx(int value_px) noexcept
{
    if (value_px <= 0) {
        return 0;
    }
    return ((value_px + (kCharPixelDimension / 2)) / kCharPixelDimension) * kCharPixelDimension;
}

// Holds normalized left and dilated right contours (plus optional 8x8 cell
// row contours for text-mode clearance) for one non-blank tile inside the
// bounded optical pair-search pool.
struct OpticalPairGlyph {
    int tile_index = 0;
    bool is_multicolor = false;
    int ink_width = 0;
    int advance_width = 0;
    std::vector<int> left_col;
    std::vector<int> dilated_right;
    std::vector<int> cell_left;
    std::vector<int> cell_right;
};

// Replaces UTF-16 surrogates and values above U+10FFFF with 0U. Returns a valid
// Unicode scalar or 0U so stored labels remain safe for UCS-4 text handling.
[[nodiscard]] char32_t SanitizeCodePoint(char32_t code_point) noexcept
{
    if (code_point > kMaxUnicodeScalar
        || (code_point >= kSurrogateMin && code_point <= kSurrogateMax)) {
        return 0U;
    }
    return code_point;
}

// Clamps a glyph left margin in pixels to `[-kMaxDeltaPx, kMaxDeltaPx]`.
[[nodiscard]] int16_t ClampLeftMargin(int margin_px) noexcept
{
    return static_cast<int16_t>(std::clamp(
        margin_px,
        -vchar64::FontKerningTable::kMaxDeltaPx,
        vchar64::FontKerningTable::kMaxDeltaPx));
}

// Clamps a glyph advance width in pixels to `[0, kMaxAdvancePx]`.
[[nodiscard]] uint16_t ClampAdvanceWidth(int advance_px) noexcept
{
    return static_cast<uint16_t>(std::clamp(
        advance_px,
        0,
        vchar64::FontKerningTable::kMaxAdvancePx));
}

// Clamps a pairwise kerning adjustment in pixels to `[-kMaxDeltaPx, kMaxDeltaPx]`.
[[nodiscard]] int16_t ClampDeltaPx(int delta_px) noexcept
{
    return static_cast<int16_t>(std::clamp(
        delta_px,
        -vchar64::FontKerningTable::kMaxDeltaPx,
        vchar64::FontKerningTable::kMaxDeltaPx));
}

// Orders kerning pairs lexicographically by `(leftTile, rightTile)`.
[[nodiscard]] bool PairLess(
    const vchar64::KerningPair& lhs,
    const vchar64::KerningPair& rhs) noexcept
{
    if (lhs.leftTile != rhs.leftTile) {
        return lhs.leftTile < rhs.leftTile;
    }
    return lhs.rightTile < rhs.rightTile;
}

// Returns true when `lhs` and `rhs` address the same `(leftTile, rightTile)` pair.
[[nodiscard]] bool PairKeyEqual(
    const vchar64::KerningPair& lhs,
    const vchar64::KerningPair& rhs) noexcept
{
    return lhs.leftTile == rhs.leftTile && lhs.rightTile == rhs.rightTile;
}

// Returns the opposite-case ASCII letter for code_point, or 0U for non-ASCII
// and non-letter scalars.
[[nodiscard]] char32_t AsciiCaseFold(char32_t code_point) noexcept
{
    if (code_point >= U'A' && code_point <= U'Z') {
        return code_point + 32U;
    }
    if (code_point >= U'a' && code_point <= U'z') {
        return code_point - 32U;
    }
    return 0U;
}

// Writes value as 16-bit little-endian bytes at write_offset and advances
// write_offset by 2.
void WriteUint16Le(std::vector<uint8_t>& output, size_t& write_offset, uint16_t value) noexcept
{
    qToLittleEndian<quint16>(value, output.data() + write_offset);
    write_offset += 2U;
}

// Writes signed value as two's-complement 8-bit or 16-bit little-endian bytes.
void WriteSignedMetric(
    std::vector<uint8_t>& output,
    size_t& write_offset,
    int16_t value,
    bool use_16bit) noexcept
{
    if (use_16bit) {
        WriteUint16Le(output, write_offset, static_cast<uint16_t>(value));
    } else {
        output[write_offset++] = static_cast<uint8_t>(static_cast<int8_t>(value));
    }
}

// Writes unsigned value as 8-bit or 16-bit little-endian bytes.
void WriteUnsignedValue(
    std::vector<uint8_t>& output,
    size_t& write_offset,
    uint16_t value,
    bool use_16bit) noexcept
{
    if (use_16bit) {
        WriteUint16Le(output, write_offset, value);
    } else {
        output[write_offset++] = static_cast<uint8_t>(value);
    }
}

// Extracts per-row left and right foreground ink bounds (and per-char-row 8x8
// cell occupancy bounds, or -1 for blank rows) across all in-range Arbitrary or
// Formulaic sub-cells of `tile_index`, resolving ECM bank bits via
// `effectiveCharIndex()` and per-character-definition multicolor flags when
// enabled. When `include_ecm_background_cells` is true, non-zero ECM background
// banks also mark their 8x8 sub-cell occupied so text-mode cell kerning never
// overwrites visible background tiles. Returns true when the tile contains ink
// and writes tight `out_min_x`, `out_max_x`, and `out_tile_has_multicolor`.
[[nodiscard]] bool ExtractTileRowExtents(
    const State& state,
    int tile_index,
    int tile_width_chars,
    int tile_height_chars,
    int active_char_count,
    bool is_per_char_def,
    bool default_multicolor,
    bool include_ecm_background_cells,
    std::vector<int>& row_left,
    std::vector<int>& row_right,
    std::vector<int>& cell_left,
    std::vector<int>& cell_right,
    int& out_min_x,
    int& out_max_x,
    bool& out_tile_has_multicolor) noexcept
{
    std::fill(row_left.begin(), row_left.end(), -1);
    std::fill(row_right.begin(), row_right.end(), -1);
    std::fill(cell_left.begin(), cell_left.end(), -1);
    std::fill(cell_right.begin(), cell_right.end(), -1);

    int min_x = tile_width_chars * kCharPixelDimension;
    int max_x = -1;
    out_tile_has_multicolor = is_per_char_def ? false : default_multicolor;

    for (int sub_y = 0; sub_y < tile_height_chars; ++sub_y) {
        const int base_y = sub_y * kCharPixelDimension;
        const size_t cell_row = static_cast<size_t>(sub_y);
        for (int sub_x = 0; sub_x < tile_width_chars; ++sub_x) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            if (char_index < 0 || char_index >= active_char_count) {
                continue;
            }
            const bool sub_is_multicolor = is_per_char_def
                ? state.shouldBeDisplayedInMulticolorForChar(char_index)
                : default_multicolor;
            if (sub_is_multicolor) {
                out_tile_has_multicolor = true;
            }

            const int base_x = sub_x * kCharPixelDimension;
            bool sub_cell_occupied = false;

            if (include_ecm_background_cells
                && (((static_cast<unsigned int>(char_index) >> 6U) & 0x03U) != 0U)) {
                sub_cell_occupied = true;
                const int cell_right_px = base_x + kCharPixelDimension - 1;
                for (int local_y = 0; local_y < kCharPixelDimension; ++local_y) {
                    const size_t row_y = static_cast<size_t>(base_y + local_y);
                    if (row_left[row_y] == -1 || base_x < row_left[row_y]) {
                        row_left[row_y] = base_x;
                    }
                    if (cell_right_px > row_right[row_y]) {
                        row_right[row_y] = cell_right_px;
                    }
                }
                min_x = std::min(min_x, base_x);
                max_x = std::max(max_x, cell_right_px);
            } else {
                const int effective_char = state.effectiveCharIndex(char_index);
                const uint8_t* const glyph_bytes = state.getCharAtIndex(effective_char);
                if (glyph_bytes == nullptr) {
                    continue;
                }

                for (int local_y = 0; local_y < kCharPixelDimension; ++local_y) {
                    const uint8_t row_byte = glyph_bytes[local_y];
                    if (row_byte == 0U) {
                        continue;
                    }
                    sub_cell_occupied = true;
                    const size_t row_y = static_cast<size_t>(base_y + local_y);
                    if (sub_is_multicolor) {
                        for (int pair_x = 0; pair_x < 4; ++pair_x) {
                            const unsigned int pair_bits = (static_cast<unsigned int>(row_byte)
                                                               >> static_cast<unsigned int>(6 - pair_x * 2))
                                & 0x03U;
                            if (pair_bits == 0U) {
                                continue;
                            }
                            const int left_px = base_x + pair_x * 2;
                            const int right_px = left_px + 1;
                            if (row_left[row_y] == -1 || left_px < row_left[row_y]) {
                                row_left[row_y] = left_px;
                            }
                            if (right_px > row_right[row_y]) {
                                row_right[row_y] = right_px;
                            }
                            min_x = std::min(min_x, left_px);
                            max_x = std::max(max_x, right_px);
                        }
                    } else {
                        for (int local_x = 0; local_x < kCharPixelDimension; ++local_x) {
                            const unsigned int bit = (static_cast<unsigned int>(row_byte)
                                                         >> static_cast<unsigned int>(7 - local_x))
                                & 0x01U;
                            if (bit == 0U) {
                                continue;
                            }
                            const int pixel_x = base_x + local_x;
                            if (row_left[row_y] == -1 || pixel_x < row_left[row_y]) {
                                row_left[row_y] = pixel_x;
                            }
                            if (pixel_x > row_right[row_y]) {
                                row_right[row_y] = pixel_x;
                            }
                            min_x = std::min(min_x, pixel_x);
                            max_x = std::max(max_x, pixel_x);
                        }
                    }
                }
            }

            if (sub_cell_occupied) {
                if (cell_left[cell_row] == -1 || sub_x < cell_left[cell_row]) {
                    cell_left[cell_row] = sub_x;
                }
                if (sub_x > cell_right[cell_row]) {
                    cell_right[cell_row] = sub_x;
                }
            }
        }
    }

    if (max_x < 0) {
        out_min_x = 0;
        out_max_x = -1;
        return false;
    }
    out_min_x = min_x;
    out_max_x = max_x;
    return true;
}

// Normalizes pixel-row bounds relative to `left_margin`, dilates the right
// contour across +/-vertical_clearance rows, and (when `track_cell_contours` is
// true) normalizes 8x8 cell bounds relative to `left_margin / 8`. Preserves -1
// for blank rows and returns the contour profile for pairwise fitting.
[[nodiscard]] OpticalPairGlyph BuildOpticalPairGlyph(
    int tile_index,
    bool is_multicolor,
    int left_margin,
    int ink_width,
    int advance_width,
    int vertical_clearance,
    bool track_cell_contours,
    const std::vector<int>& row_left,
    const std::vector<int>& row_right,
    const std::vector<int>& cell_left,
    const std::vector<int>& cell_right)
{
    const size_t tile_pixel_height = row_left.size();
    OpticalPairGlyph profile;
    profile.tile_index = tile_index;
    profile.is_multicolor = is_multicolor;
    profile.ink_width = ink_width;
    profile.advance_width = advance_width;
    profile.left_col.assign(tile_pixel_height, -1);
    profile.dilated_right.assign(tile_pixel_height, -1);

    std::vector<int> normalized_right(tile_pixel_height, -1);
    for (size_t row = 0U; row < tile_pixel_height; ++row) {
        if (row_left[row] != -1) {
            profile.left_col[row] = row_left[row] - left_margin;
        }
        if (row_right[row] != -1) {
            normalized_right[row] = row_right[row] - left_margin;
        }
    }

    const int pixel_height = static_cast<int>(tile_pixel_height);
    for (int row = 0; row < pixel_height; ++row) {
        const int window_start = std::max(0, row - vertical_clearance);
        const int window_end = std::min(pixel_height - 1, row + vertical_clearance);
        int max_right = -1;
        for (int sample_row = window_start; sample_row <= window_end; ++sample_row) {
            const int candidate = normalized_right[static_cast<size_t>(sample_row)];
            if (candidate > max_right) {
                max_right = candidate;
            }
        }
        profile.dilated_right[static_cast<size_t>(row)] = max_right;
    }

    if (track_cell_contours) {
        const size_t tile_cell_height = cell_left.size();
        const int left_char_col = left_margin / kCharPixelDimension;
        profile.cell_left.assign(tile_cell_height, -1);
        profile.cell_right.assign(tile_cell_height, -1);
        for (size_t cell_row = 0U; cell_row < tile_cell_height; ++cell_row) {
            if (cell_left[cell_row] != -1) {
                profile.cell_left[cell_row] = cell_left[cell_row] - left_char_col;
            }
            if (cell_right[cell_row] != -1) {
                profile.cell_right[cell_row] = cell_right[cell_row] - left_char_col;
            }
        }
    }

    return profile;
}

} // namespace

namespace vchar64 {

bool FontKerningTable::isEmpty() const noexcept
{
    return !enabled || glyphs.empty();
}

int16_t FontKerningTable::pairDelta(uint16_t left_tile, uint16_t right_tile) const noexcept
{
    if (!enabled || pairs.empty()) {
        return 0;
    }
    const KerningPair target { left_tile, right_tile, 0 };
    const auto it = std::lower_bound(pairs.cbegin(), pairs.cend(), target, PairLess);
    if (it != pairs.cend() && it->leftTile == left_tile && it->rightTile == right_tile) {
        return it->deltaPx;
    }
    return 0;
}

void FontKerningTable::setPairDelta(uint16_t left_tile, uint16_t right_tile, int16_t delta_px)
{
    if (!enabled
        || static_cast<size_t>(left_tile) >= glyphs.size()
        || static_cast<size_t>(right_tile) >= glyphs.size()) {
        return;
    }

    const int16_t clamped_delta = ClampDeltaPx(delta_px);
    const KerningPair target { left_tile, right_tile, clamped_delta };
    const auto it = std::lower_bound(pairs.begin(), pairs.end(), target, PairLess);
    const bool found = (it != pairs.end() && it->leftTile == left_tile && it->rightTile == right_tile);

    if (clamped_delta == 0) {
        if (found) {
            pairs.erase(it);
        }
        return;
    }

    if (found) {
        it->deltaPx = clamped_delta;
        return;
    }

    if (pairs.size() >= static_cast<size_t>(kMaxPairs)) {
        return;
    }
    pairs.insert(it, target);
}

void FontKerningTable::normalize(int tile_count, int tile_pixel_width)
{
    defaultTrackingPx = static_cast<uint8_t>(std::clamp<int>(defaultTrackingPx, 0, kMaxTrackingPx));

    if (!enabled || tile_count <= 0) {
        enabled = false;
        glyphs.clear();
        pairs.clear();
        return;
    }

    const uint16_t default_advance = ClampAdvanceWidth(tile_pixel_width);
    const size_t target_count = static_cast<size_t>(tile_count);
    if (glyphs.size() > target_count) {
        glyphs.resize(target_count);
    } else if (glyphs.size() < target_count) {
        glyphs.resize(target_count, GlyphSpacingMetric { 0, default_advance, 0U });
    }

    for (GlyphSpacingMetric& glyph : glyphs) {
        glyph.leftMargin = ClampLeftMargin(glyph.leftMargin);
        glyph.advanceWidth = ClampAdvanceWidth(glyph.advanceWidth);
        glyph.codePoint = SanitizeCodePoint(glyph.codePoint);
    }

    std::vector<KerningPair> cleaned_pairs;
    cleaned_pairs.reserve(pairs.size());
    for (const KerningPair& pair : pairs) {
        if (static_cast<int>(pair.leftTile) >= tile_count
            || static_cast<int>(pair.rightTile) >= tile_count) {
            continue;
        }
        const int16_t clamped_delta = ClampDeltaPx(pair.deltaPx);
        if (clamped_delta == 0) {
            continue;
        }
        cleaned_pairs.push_back(KerningPair { pair.leftTile, pair.rightTile, clamped_delta });
    }

    std::stable_sort(cleaned_pairs.begin(), cleaned_pairs.end(), PairLess);
    cleaned_pairs.erase(
        std::unique(cleaned_pairs.begin(), cleaned_pairs.end(), PairKeyEqual),
        cleaned_pairs.end());
    if (cleaned_pairs.size() > static_cast<size_t>(kMaxPairs)) {
        cleaned_pairs.resize(static_cast<size_t>(kMaxPairs));
    }
    pairs = std::move(cleaned_pairs);
}

void FontKerningTable::onTileInserted(
    int insert_index,
    const GlyphSpacingMetric& metric,
    int new_tile_count)
{
    if (!enabled) {
        return;
    }
    if (new_tile_count <= 0) {
        normalize(new_tile_count, 0);
        return;
    }

    const int clamped_insert = std::clamp(insert_index, 0, static_cast<int>(glyphs.size()));
    GlyphSpacingMetric clean_metric = metric;
    clean_metric.leftMargin = ClampLeftMargin(clean_metric.leftMargin);
    clean_metric.advanceWidth = ClampAdvanceWidth(clean_metric.advanceWidth);
    clean_metric.codePoint = SanitizeCodePoint(clean_metric.codePoint);

    glyphs.insert(glyphs.begin() + static_cast<std::ptrdiff_t>(clamped_insert), clean_metric);

    std::vector<KerningPair> shifted_pairs;
    shifted_pairs.reserve(pairs.size());
    for (const KerningPair& pair : pairs) {
        int left = static_cast<int>(pair.leftTile);
        int right = static_cast<int>(pair.rightTile);
        if (left >= clamped_insert) {
            ++left;
        }
        if (right >= clamped_insert) {
            ++right;
        }
        if (left >= 0 && left < new_tile_count && right >= 0 && right < new_tile_count) {
            shifted_pairs.push_back(KerningPair {
                static_cast<uint16_t>(left),
                static_cast<uint16_t>(right),
                pair.deltaPx });
        }
    }
    pairs = std::move(shifted_pairs);

    normalize(new_tile_count, static_cast<int>(clean_metric.advanceWidth));
}

void FontKerningTable::onTileRemoved(int remove_index, int new_tile_count)
{
    if (!enabled) {
        return;
    }
    // Return before shifting pairs when remove_index is out of bounds so negative
    // indices never match tile 0 or corrupt existing pair indices.
    if (new_tile_count <= 0
        || remove_index < 0
        || static_cast<size_t>(remove_index) >= glyphs.size()) {
        normalize(new_tile_count, 0);
        return;
    }

    glyphs.erase(glyphs.begin() + static_cast<std::ptrdiff_t>(remove_index));

    std::vector<KerningPair> updated_pairs;
    updated_pairs.reserve(pairs.size());
    for (const KerningPair& pair : pairs) {
        const int left = static_cast<int>(pair.leftTile);
        const int right = static_cast<int>(pair.rightTile);
        if (left == remove_index || right == remove_index) {
            continue;
        }
        const int new_left = (left > remove_index) ? (left - 1) : left;
        const int new_right = (right > remove_index) ? (right - 1) : right;
        if (new_left >= 0 && new_left < new_tile_count
            && new_right >= 0 && new_right < new_tile_count) {
            updated_pairs.push_back(KerningPair {
                static_cast<uint16_t>(new_left),
                static_cast<uint16_t>(new_right),
                pair.deltaPx });
        }
    }
    pairs = std::move(updated_pairs);

    normalize(new_tile_count, 0);
}

void FontKerningTable::remapTilesFromSurvivors(
    const std::vector<int>& new_to_old_survivor,
    int new_tile_count,
    int tile_pixel_width)
{
    if (!enabled) {
        return;
    }
    if (new_tile_count <= 0) {
        normalize(new_tile_count, tile_pixel_width);
        return;
    }

    const int old_count = static_cast<int>(glyphs.size());
    const GlyphSpacingMetric default_metric { 0, ClampAdvanceWidth(tile_pixel_width), 0U };
    std::vector<GlyphSpacingMetric> remapped_glyphs(
        static_cast<size_t>(new_tile_count),
        default_metric);
    std::vector<int> old_to_new(static_cast<size_t>(old_count), -1);

    const int map_limit = std::min(new_tile_count, static_cast<int>(new_to_old_survivor.size()));
    for (int new_tile = 0; new_tile < map_limit; ++new_tile) {
        const int old_tile = new_to_old_survivor[static_cast<size_t>(new_tile)];
        if (old_tile < 0 || old_tile >= old_count) {
            continue;
        }
        remapped_glyphs[static_cast<size_t>(new_tile)] = glyphs[static_cast<size_t>(old_tile)];
        // Record only the first surviving representative so dropped duplicate tiles
        // stay at -1 and never overwrite survivor kerning pairs.
        if (old_to_new[static_cast<size_t>(old_tile)] < 0) {
            old_to_new[static_cast<size_t>(old_tile)] = new_tile;
        }
    }

    std::vector<KerningPair> remapped_pairs;
    remapped_pairs.reserve(pairs.size());
    for (const KerningPair& pair : pairs) {
        const int old_left = static_cast<int>(pair.leftTile);
        const int old_right = static_cast<int>(pair.rightTile);
        if (old_left < 0 || old_left >= old_count || old_right < 0 || old_right >= old_count) {
            continue;
        }
        const int new_left = old_to_new[static_cast<size_t>(old_left)];
        const int new_right = old_to_new[static_cast<size_t>(old_right)];
        if (new_left < 0 || new_right < 0) {
            continue;
        }
        remapped_pairs.push_back(KerningPair {
            static_cast<uint16_t>(new_left),
            static_cast<uint16_t>(new_right),
            pair.deltaPx });
    }

    glyphs = std::move(remapped_glyphs);
    pairs = std::move(remapped_pairs);
    normalize(new_tile_count, tile_pixel_width);
}

int FontKerningTable::findTileForCodePoint(char32_t code_point) const noexcept
{
    if (!enabled || code_point == 0U) {
        return -1;
    }
    for (size_t tile_index = 0U; tile_index < glyphs.size(); ++tile_index) {
        if (glyphs[tile_index].codePoint == code_point) {
            return static_cast<int>(tile_index);
        }
    }
    return -1;
}

OpticalKerningResult computeOpticalFontKerning(
    const State& state,
    const OpticalKerningOptions& options,
    const std::vector<char32_t>* existing_labels)
{
    OpticalKerningResult result;

    const int tile_count = state.maxTiles();
    if (tile_count <= 0) {
        return result;
    }

    const State::TileProperties tile_properties = state.tileProperties();
    const int tile_width_chars = std::max(1, tile_properties.size.width());
    const int tile_height_chars = std::max(1, tile_properties.size.height());
    const int tile_pixel_width = tile_width_chars * kCharPixelDimension;
    const int tile_pixel_height = tile_height_chars * kCharPixelDimension;
    const int active_char_count = state.activeCharCount();

    const int base_tracking = std::clamp(options.trackingPx, 0, FontKerningTable::kMaxTrackingPx);
    const int vertical_clearance = std::clamp(tile_pixel_height / 16, 1, 3);
    const int min_abs_option = std::max(1, options.minAbsDeltaPx);
    const bool is_eight_px_grid = (options.gridAlignment != FontKerningGridAlignment::kPixel);
    const bool is_char_cell_grid = (options.gridAlignment == FontKerningGridAlignment::kEightPxCharCell);
    const bool include_ecm_background_cells = is_char_cell_grid && state.isExtendedColorMode();

    result.table.enabled = true;
    result.table.defaultTrackingPx = static_cast<uint8_t>(base_tracking);
    result.table.glyphs.resize(static_cast<size_t>(tile_count));

    std::vector<bool> tile_is_multicolor(static_cast<size_t>(tile_count), false);
    std::vector<bool> tile_is_blank(static_cast<size_t>(tile_count), true);
    std::vector<int> nonblank_ink_widths;
    nonblank_ink_widths.reserve(static_cast<size_t>(tile_count));

    // Skip contour collection when callers need per-glyph ink bounds only (for
    // example, Stage 2 TrueType Native pixel-aligned mode overrides advances and pairs).
    std::vector<OpticalPairGlyph> pair_glyphs;
    if (options.computePairs) {
        pair_glyphs.reserve(static_cast<size_t>(
            std::min(tile_count, FontKerningTable::kMaxOpticalPairGlyphs)));
    }

    std::vector<int> row_left(static_cast<size_t>(tile_pixel_height), -1);
    std::vector<int> row_right(static_cast<size_t>(tile_pixel_height), -1);
    std::vector<int> cell_left(static_cast<size_t>(tile_height_chars), -1);
    std::vector<int> cell_right(static_cast<size_t>(tile_height_chars), -1);

    const bool is_per_char_def = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);

    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        const size_t tile_slot = static_cast<size_t>(tile_index);
        const bool default_multicolor = state.shouldBeDisplayedInMulticolor2(tile_index);
        bool is_multicolor = default_multicolor;

        char32_t label = 0U;
        if (existing_labels != nullptr && tile_slot < existing_labels->size()) {
            label = SanitizeCodePoint((*existing_labels)[tile_slot]);
        }

        int min_x = 0;
        int max_x = -1;
        const bool has_ink = ExtractTileRowExtents(
            state,
            tile_index,
            tile_width_chars,
            tile_height_chars,
            active_char_count,
            is_per_char_def,
            default_multicolor,
            include_ecm_background_cells,
            row_left,
            row_right,
            cell_left,
            cell_right,
            min_x,
            max_x,
            is_multicolor);
        tile_is_multicolor[tile_slot] = is_multicolor;

        if (!has_ink) {
            tile_is_blank[tile_slot] = true;
            result.table.glyphs[tile_slot] = GlyphSpacingMetric { 0, 0U, label };
            continue;
        }

        tile_is_blank[tile_slot] = false;
        const int ink_width = max_x - min_x + 1;
        nonblank_ink_widths.push_back(ink_width);

        // Round odd tracking up to even pixels so Multicolor glyphs align on 2px columns.
        const int tile_tracking = is_multicolor
            ? (base_tracking + (base_tracking & 1))
            : base_tracking;

        int left_margin = min_x;
        int advance_width = std::min(
            FontKerningTable::kMaxAdvancePx,
            ink_width + tile_tracking);
        if (is_eight_px_grid) {
            // Snap leftMargin down to skip completely blank leading 8px columns
            // and round advanceWidth up to a multiple of 8px so every glyph draw
            // lands on an exact 8-pixel character boundary.
            left_margin = (min_x / kCharPixelDimension) * kCharPixelDimension;
            const int occupied_from_margin = (max_x - left_margin + 1) + tile_tracking;
            advance_width = std::min(
                FontKerningTable::kMaxAdvancePx,
                std::max(kCharPixelDimension, RoundUpToEightPx(occupied_from_margin)));
        }

        result.table.glyphs[tile_slot] = GlyphSpacingMetric {
            ClampLeftMargin(left_margin),
            ClampAdvanceWidth(advance_width),
            label
        };

        if (options.computePairs) {
            if (static_cast<int>(pair_glyphs.size()) < FontKerningTable::kMaxOpticalPairGlyphs) {
                pair_glyphs.push_back(BuildOpticalPairGlyph(
                    tile_index,
                    is_multicolor,
                    left_margin,
                    ink_width,
                    advance_width,
                    vertical_clearance,
                    is_char_cell_grid,
                    row_left,
                    row_right,
                    cell_left,
                    cell_right));
            } else {
                result.pairSearchTruncated = true;
            }
        }
    }

    // Derive blank-tile space width from 35% of the median non-blank ink width,
    // or half a tile when the entire font is blank.
    const bool has_any_nonblank = !nonblank_ink_widths.empty();
    double median_ink_width = 0.0;
    if (has_any_nonblank) {
        std::sort(nonblank_ink_widths.begin(), nonblank_ink_widths.end());
        const size_t mid = nonblank_ink_widths.size() / 2U;
        if ((nonblank_ink_widths.size() % 2U) == 1U) {
            median_ink_width = static_cast<double>(nonblank_ink_widths[mid]);
        } else {
            median_ink_width = 0.5 * static_cast<double>(nonblank_ink_widths[mid - 1U] + nonblank_ink_widths[mid]);
        }
    }

    // Cap min_blank at tile_pixel_width so std::clamp preserves lo <= hi even
    // for 1x1 8-pixel tiles with trackingPx set to 64.
    const int min_blank = is_eight_px_grid
        ? std::min(tile_pixel_width, std::max(kCharPixelDimension, RoundUpToEightPx(base_tracking)))
        : std::min(tile_pixel_width, std::max(2, base_tracking));
    const int raw_space = has_any_nonblank
        ? qRound(0.35 * median_ink_width)
        : (tile_pixel_width / 2);
    const int snapped_space = is_eight_px_grid
        ? RoundNearestEightPx(raw_space)
        : raw_space;
    const int clamped_space = std::clamp(snapped_space, min_blank, tile_pixel_width);

    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        const size_t tile_slot = static_cast<size_t>(tile_index);
        if (!tile_is_blank[tile_slot]) {
            continue;
        }
        int space_advance = clamped_space;
        if (!is_eight_px_grid && tile_is_multicolor[tile_slot] && (space_advance & 1) != 0) {
            space_advance = std::min(tile_pixel_width, space_advance + 1);
        }
        result.table.glyphs[tile_slot].advanceWidth = ClampAdvanceWidth(space_advance);
    }

    if (!options.computePairs) {
        return result;
    }

    // Evaluate ordered non-blank pairs within the bounded silhouette pool.
    std::vector<KerningPair> candidates;
    const size_t pool_size = pair_glyphs.size();
    const size_t row_count = static_cast<size_t>(tile_pixel_height);
    const size_t cell_row_count = static_cast<size_t>(tile_height_chars);

    for (size_t left_pos = 0U; left_pos < pool_size; ++left_pos) {
        const OpticalPairGlyph& left_glyph = pair_glyphs[left_pos];
        const int max_tuck = is_eight_px_grid
            ? std::max(kCharPixelDimension, (left_glyph.advance_width * 2) / 3)
            : ((left_glyph.ink_width * 2) / 3);

        for (size_t right_pos = 0U; right_pos < pool_size; ++right_pos) {
            const OpticalPairGlyph& right_glyph = pair_glyphs[right_pos];
            const bool pair_is_multicolor = left_glyph.is_multicolor || right_glyph.is_multicolor;
            const int step = is_eight_px_grid ? kCharPixelDimension : (pair_is_multicolor ? 2 : 1);
            const int pair_tracking = pair_is_multicolor
                ? (base_tracking + (base_tracking & 1))
                : base_tracking;
            const int min_abs_delta = std::max(min_abs_option, step);

            bool has_vertical_overlap = false;
            int tightest_x = std::numeric_limits<int>::min();
            for (size_t row = 0U; row < row_count; ++row) {
                const int left_dilated_right = left_glyph.dilated_right[row];
                const int right_left_edge = right_glyph.left_col[row];
                if (left_dilated_right == -1 || right_left_edge == -1) {
                    continue;
                }
                has_vertical_overlap = true;
                const int required_x = left_dilated_right + 1 + pair_tracking - right_left_edge;
                if (required_x > tightest_x) {
                    tightest_x = required_x;
                }
            }

            // Skip pairs with no overlapping rows (such as apostrophe plus period) so
            // disjoint punctuation never stacks vertically.
            if (!has_vertical_overlap) {
                continue;
            }

            // Enforce 8x8 character-cell non-collision for pure Screen RAM text mode.
            if (is_char_cell_grid) {
                for (size_t cell_row = 0U; cell_row < cell_row_count; ++cell_row) {
                    const int left_cell_right = left_glyph.cell_right[cell_row];
                    const int right_cell_left = right_glyph.cell_left[cell_row];
                    if (left_cell_right == -1 || right_cell_left == -1) {
                        continue;
                    }
                    const int required_cell_x = (left_cell_right + 1 - right_cell_left) * kCharPixelDimension;
                    if (required_cell_x > tightest_x) {
                        tightest_x = required_cell_x;
                    }
                }
            }

            const int raw_delta = tightest_x - left_glyph.advance_width;
            const int min_advance = std::max(step, pair_tracking);
            // Cap min_delta at 0 so std::clamp preserves lo <= hi on mixed Hi-Res and
            // Multicolor pairs where min_advance exceeds left_glyph.advance_width.
            const int min_delta = std::min(
                0,
                std::max(-max_tuck, min_advance - left_glyph.advance_width));
            int delta = std::clamp(raw_delta, min_delta, 0);
            // Truncate delta toward zero by step so Multicolor and 8px-aligned grids
            // only tuck when full grid clearance exists.
            delta = (delta / step) * step;
            delta = static_cast<int>(ClampDeltaPx(delta));

            if (std::abs(delta) >= min_abs_delta) {
                candidates.push_back(KerningPair {
                    static_cast<uint16_t>(left_glyph.tile_index),
                    static_cast<uint16_t>(right_glyph.tile_index),
                    static_cast<int16_t>(delta) });
            }
        }
    }

    // Retain the largest |deltaPx| pairs deterministically when candidates exceed
    // kMaxPairs, then restore canonical (leftTile, rightTile) order.
    if (candidates.size() > static_cast<size_t>(FontKerningTable::kMaxPairs)) {
        result.pairCountTruncated = true;
        std::sort(
            candidates.begin(),
            candidates.end(),
            [](const KerningPair& lhs, const KerningPair& rhs) noexcept {
                const int lhs_abs = std::abs(static_cast<int>(lhs.deltaPx));
                const int rhs_abs = std::abs(static_cast<int>(rhs.deltaPx));
                if (lhs_abs != rhs_abs) {
                    return lhs_abs > rhs_abs;
                }
                return PairLess(lhs, rhs);
            });
        candidates.resize(static_cast<size_t>(FontKerningTable::kMaxPairs));
        std::sort(candidates.begin(), candidates.end(), PairLess);
    }

    result.table.pairs = std::move(candidates);
    return result;
}

std::vector<uint16_t> mapSampleTextToTiles(
    const State& state,
    const FontKerningTable& table,
    const QString& text)
{
    std::vector<uint16_t> mapped_tiles;
    const int max_tiles = state.maxTiles();
    if (max_tiles <= 0 || text.isEmpty()) {
        return mapped_tiles;
    }

    bool has_labels = false;
    if (table.enabled) {
        for (const GlyphSpacingMetric& glyph : table.glyphs) {
            if (glyph.codePoint != 0U) {
                has_labels = true;
                break;
            }
        }
    }

    const QList<uint> code_points = text.toUcs4();
    mapped_tiles.reserve(static_cast<size_t>(code_points.size()));

    if (has_labels) {
        for (const uint raw_code_point : code_points) {
            const char32_t code_point = static_cast<char32_t>(raw_code_point);
            int tile_index = table.findTileForCodePoint(code_point);
            if (tile_index < 0) {
                const char32_t folded = AsciiCaseFold(code_point);
                if (folded != 0U) {
                    tile_index = table.findTileForCodePoint(folded);
                }
            }
            if (tile_index >= 0 && tile_index < max_tiles) {
                mapped_tiles.push_back(static_cast<uint16_t>(tile_index));
            }
        }
        return mapped_tiles;
    }

    const bool is_default_c64_mapping = !state.hasCustomKeyMap()
        && (state.getKeyboardMapping() == State::KEYBOARD_MAPPING_C64);
    for (const uint raw_code_point : code_points) {
        const char32_t code_point = static_cast<char32_t>(raw_code_point);
        if (code_point > 0x7FU) {
            continue;
        }
        int tile_index = -1;
        if (is_default_c64_mapping && code_point >= U'A' && code_point <= U'Z') {
            // Map ASCII 'A'..'Z' to screen codes 1..26 on default C64 Upper/Graphics ROMs
            // instead of PETSCII uppercase graphics at 65..90.
            tile_index = static_cast<int>(code_point - U'A' + 1U);
        } else {
            tile_index = static_cast<int>(
                utilsAsciiToScreenCode(&state, static_cast<quint8>(code_point)));
        }
        if (tile_index >= 0 && tile_index < max_tiles) {
            mapped_tiles.push_back(static_cast<uint16_t>(tile_index));
        }
    }
    return mapped_tiles;
}

std::vector<uint8_t> serializeKerningBinary(
    const FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars)
{
    if (!table.enabled
        || table.glyphs.empty()
        || tile_width_chars < 1 || tile_width_chars > State::MAX_TILE_WIDTH
        || tile_height_chars < 1 || tile_height_chars > State::MAX_TILE_HEIGHT) {
        return { };
    }

    FontKerningTable normalized = table;
    const int glyph_count = static_cast<int>(
        std::min<size_t>(normalized.glyphs.size(), static_cast<size_t>(kMaxBinaryGlyphCount)));
    normalized.normalize(glyph_count, tile_width_chars * 8);
    if (!normalized.enabled || normalized.glyphs.empty()) {
        return { };
    }

    // Select 16-bit tile indices and 16-bit signed/unsigned metrics independently
    // so standard fonts stay compact in 8-bit format.
    const bool index_width_16 = (normalized.glyphs.size() > 256U);
    bool metric_width_16 = false;
    for (const GlyphSpacingMetric& glyph : normalized.glyphs) {
        if (glyph.leftMargin < -128 || glyph.leftMargin > 127 || glyph.advanceWidth > 255U) {
            metric_width_16 = true;
            break;
        }
    }
    if (!metric_width_16) {
        for (const KerningPair& pair : normalized.pairs) {
            if (pair.deltaPx < -128 || pair.deltaPx > 127) {
                metric_width_16 = true;
                break;
            }
        }
    }

    const uint8_t flags = static_cast<uint8_t>(
        (index_width_16 ? kBinaryFlagIndexWidth16 : uint8_t { 0U })
        | (metric_width_16 ? kBinaryFlagMetricWidth16 : uint8_t { 0U }));

    const size_t num_glyphs = normalized.glyphs.size();
    const size_t num_pairs = normalized.pairs.size();
    const size_t index_bytes = index_width_16 ? 2U : 1U;
    const size_t metric_bytes = metric_width_16 ? 2U : 1U;
    const size_t total_bytes = 8U
        + num_glyphs * (2U * metric_bytes)
        + num_pairs * (2U * index_bytes + metric_bytes);

    std::vector<uint8_t> output(total_bytes, 0U);
    size_t write_offset = 0U;

    WriteUint16Le(output, write_offset, static_cast<uint16_t>(num_glyphs));
    WriteUint16Le(output, write_offset, static_cast<uint16_t>(num_pairs));
    output[write_offset++] = flags;
    output[write_offset++] = normalized.defaultTrackingPx;
    output[write_offset++] = static_cast<uint8_t>(tile_width_chars);
    output[write_offset++] = static_cast<uint8_t>(tile_height_chars);

    for (const GlyphSpacingMetric& glyph : normalized.glyphs) {
        WriteSignedMetric(output, write_offset, glyph.leftMargin, metric_width_16);
    }
    for (const GlyphSpacingMetric& glyph : normalized.glyphs) {
        WriteUnsignedValue(output, write_offset, glyph.advanceWidth, metric_width_16);
    }
    for (const KerningPair& pair : normalized.pairs) {
        WriteUnsignedValue(output, write_offset, pair.leftTile, index_width_16);
        WriteUnsignedValue(output, write_offset, pair.rightTile, index_width_16);
        WriteSignedMetric(output, write_offset, pair.deltaPx, metric_width_16);
    }

    return output;
}

} // namespace vchar64
