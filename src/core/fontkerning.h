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

#ifndef VCHAR64_CORE_FONTKERNING_H_
#define VCHAR64_CORE_FONTKERNING_H_

// Headless proportional glyph metrics, optical silhouette kerning solver,
// sample-text mapper, and compact sparse binary serializer. Forward-declares
// `State` without including `state.h` so `State` can embed `FontKerningTable`
// while keeping core headers acyclic.

#include <cstdint>
#include <vector>

#include <QString>

class State;

namespace vchar64 {

// Selects the algorithm that computes proportional glyph metrics and pairwise
// kerning.
enum class FontKerningAlgorithm : uint8_t {
    // Computes metrics and pairs from quantized C64 tile silhouettes.
    kOptical = 0,
    // Extracts native Qt/HarfBuzz advances, left bearings, and pairs during
    // TrueType import.
    kTrueType = 1,
};

// Selects horizontal grid quantization and pairwise collision rules for
// proportional glyph metrics and kerning.
enum class FontKerningGridAlignment : uint8_t {
    // Pixel-level spacing: 1 px for Hi-Res/ECM, 2 px for Multicolor.
    kPixel = 0,
    // 8-pixel byte/column-aligned spacing with pixel-row silhouette clearance
    // (zero bit-shifting for byte-aligned Bitmap ORA blits).
    kEightPxBitmap = 1,
    // 8-pixel character-column spacing with 8x8 cell non-collision (safe for
    // pure VIC-II Screen RAM text-mode blits skipping blank cells).
    kEightPxCharCell = 2,
};

// Per-tile proportional horizontal spacing metrics in display pixels.
struct GlyphSpacingMetric {
    // Signed display-pixel offset in [-256..+256]. Placement computes
    // `draw_x = cursor_x - leftMargin`.
    int16_t leftMargin = 0;
    // Proportional display-pixel advance in [0..512].
    uint16_t advanceWidth = 0U;
    // Optional Unicode scalar (0 when unlabeled). Normalizers replace
    // surrogates and values above 0x10FFFF with 0.
    char32_t codePoint = 0U;

    [[nodiscard]] bool operator==(const GlyphSpacingMetric& other) const noexcept = default;
};

// Sparse signed display-pixel kerning override between two ordered tile
// indices.
struct KerningPair {
    uint16_t leftTile = 0U;
    uint16_t rightTile = 0U;
    // Signed display-pixel kerning delta in [-256..+256].
    int16_t deltaPx = 0;

    [[nodiscard]] bool operator==(const KerningPair& other) const noexcept = default;
};

// Complete document-level proportional spacing and sparse pairwise kerning
// table. When `enabled` is false, `glyphs` and `pairs` stay empty and
// `isEmpty()` returns true. When `enabled` is true, `glyphs.size()` matches
// `State::maxTiles()`, and `pairs` stores strictly sorted unique
// `(leftTile, rightTile)` entries with non-zero `deltaPx`.
struct FontKerningTable {
    static constexpr int kMaxTrackingPx = 64;
    static constexpr int kMaxDeltaPx = 256;
    static constexpr int kMaxAdvancePx = 512;
    static constexpr int kMaxPairs = 65535;
    static constexpr int kMaxOpticalPairGlyphs = 256;
    static constexpr int kMaxTrueTypePairGlyphs = 128;

    bool enabled = false;
    uint8_t defaultTrackingPx = 1U;
    // Empty when disabled; matches `State::maxTiles()` when enabled.
    std::vector<GlyphSpacingMetric> glyphs;
    // Strictly sorted unique `(leftTile, rightTile)` entries with non-zero
    // `deltaPx`.
    std::vector<KerningPair> pairs;

    // Returns true when kerning is disabled or holds no glyph metrics.
    [[nodiscard]] bool isEmpty() const noexcept;

    // Returns the signed kerning delta for `(leftTile, rightTile)`, or 0 if
    // absent or disabled.
    [[nodiscard]] int16_t pairDelta(uint16_t leftTile, uint16_t rightTile) const noexcept;

    // Inserts, updates, or deletes (`deltaPx == 0`) a kerning pair up to
    // `kMaxPairs`.
    void setPairDelta(uint16_t leftTile, uint16_t rightTile, int16_t deltaPx);

    // Clamps all fields, sanitizes UTF-32 code points, resizes `glyphs`, and
    // canonicalizes `pairs`.
    void normalize(int tileCount, int tilePixelWidth);

    // Inserts `metric` at `insertIndex` and shifts pair endpoints
    // `>= insertIndex` up by 1.
    void onTileInserted(int insertIndex, const GlyphSpacingMetric& metric, int newTileCount);

    // Removes `removeIndex`, drops touching pairs, and decrements pair
    // endpoints `> removeIndex`.
    void onTileRemoved(int removeIndex, int newTileCount);

    // Remaps `glyphs` and `pairs` via `newIndex -> oldSurvivorIndex` and
    // re-sorts canonically.
    void remapTilesFromSurvivors(
        const std::vector<int>& newToOldSurvivor,
        int newTileCount,
        int tilePixelWidth);

    // Returns the lowest tile index labeled with non-zero `codePoint`, or -1 if
    // absent or disabled.
    [[nodiscard]] int findTileForCodePoint(char32_t codePoint) const noexcept;

    [[nodiscard]] bool operator==(const FontKerningTable& other) const noexcept = default;
};

// Tuning parameters for pixel-silhouette optical kerning computation.
struct OpticalKerningOptions {
    // Target horizontal display-pixel gap in [0..64].
    int trackingPx = 1;
    // Suppresses pairs with `|deltaPx| < minAbsDeltaPx` (minimum 2 for
    // Multicolor pairs, minimum 8 for 8-pixel aligned modes).
    int minAbsDeltaPx = 1;
    // Computes per-glyph metrics only and skips pairwise silhouette fitting
    // when false.
    bool computePairs = true;
    // Controls horizontal grid snapping and pairwise collision checks.
    FontKerningGridAlignment gridAlignment = FontKerningGridAlignment::kPixel;
};

// Output of `computeOpticalFontKerning()`, including complexity-cap truncation
// flags.
struct OpticalKerningResult {
    FontKerningTable table;
    // True when non-blank tiles exceed `kMaxOpticalPairGlyphs` (256).
    bool pairSearchTruncated = false;
    // True when candidate pairs exceed `kMaxPairs` (65,535).
    bool pairCountTruncated = false;
};

// Computes proportional glyph metrics and optical kerning pairs from `state`'s
// tiles. Supports all five VIC-II modes (Hi-Res, Multicolor with per-tile Color
// RAM bit-3 gating, Extended Color, Bitmap Hi-Res, and Bitmap Multicolor).
// Skips out-of-range Formulaic sub-cells, snaps Multicolor tracking and deltas
// to even pixels, and bounds pairwise search.
[[nodiscard]] OpticalKerningResult computeOpticalFontKerning(
    const State& state,
    const OpticalKerningOptions& options = { },
    const std::vector<char32_t>* existingLabels = nullptr);

// Maps Unicode sample `text` into valid in-bounds tile indices for preview
// rendering. Matches labeled `table.glyphs[i].codePoint` entries first (exact
// match, then ASCII case-fold). Falls back to C64 uppercase screen codes
// (`'A'..'Z' -> 1..26`) and `utilsAsciiToScreenCode()` for unlabeled projects.
[[nodiscard]] std::vector<uint16_t> mapSampleTextToTiles(
    const State& state,
    const FontKerningTable& table,
    const QString& text);

// Serializes `table` into VChar64's compact adaptive-width binary kerning
// format. Selects 8-bit or 16-bit LE tile indices (`flags` bit 0) and metrics
// (`flags` bit 1) independently. Returns an empty vector if `table` is
// disabled, empty, or has tile dimensions outside [1..32].
[[nodiscard]] std::vector<uint8_t> serializeKerningBinary(
    const FontKerningTable& table,
    int tileWidthChars,
    int tileHeightChars);

} // namespace vchar64

#endif // VCHAR64_CORE_FONTKERNING_H_
