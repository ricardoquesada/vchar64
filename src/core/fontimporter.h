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
 * @file fontimporter.h
 * @brief Two-stage TrueType/OpenType font-to-C64 charset, tileset, and map importer (`vchar64_core`).
 *
 * Splits font import across a deterministic two-stage boundary:
 * - **Stage 1 (`rasterizeFontGlyphs`):** Uses `Qt6::Gui` (`QFontMetricsF` on an offscreen `QImage`
 *   and `QPainter`) for two-pass tight-ink calibration, shared-baseline alignment, per-axis
 *   clamped padding, and Rec. 601 luma extraction (with 2:1 box-averaging in Multicolor modes).
 * - **Stage 2 (`convertRasterizedFontToState`):** Runs pure CPU (`QCoreApplication`-safe) 1bpp/2bpp
 *   quantization, exact deduplication with pinned blank slot `0`, overflow clamping or opt-in
 *   `vchar64::mergeItemsToBudget()` reduction, 1:1 Arbitrary tile creation, kerning assembly,
 *   and atomic `State` commit.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <QFont>
#include <QImage>
#include <QSize>
#include <QString>

#include "core/fontkerning.h"
#include "core/result.h"
#include "state.h"

namespace vchar64 {

/** @brief Built-in ordered glyph sets for C64 demo scrollers and charset fonts. */
enum class FontCharacterPreset : uint8_t {
    kUppercaseAZ = 0, /**< `" ABCDEFGHIJKLMNOPQRSTUVWXYZ"` (27 glyphs, Space at tile 0). */
    kAlphanumeric = 1, /**< `" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?-:'\"()"` (47 glyphs). */
    kC64ScreenCodes = 2, /**< Exact C64 screen codes `0..63` (`"@A-Z[\\]^_ !\"#...?"`, 64 glyphs). */
    kPrintableAscii = 3, /**< Printable ASCII `0x20..0x7E` (95 glyphs, Space at tile 0). */
    kCustom = 4, /**< User-supplied ordered character string. */
};

/** @brief Horizontal placement of each glyph's tight ink box inside its tile width. */
enum class FontHorizontalAlignment : uint8_t {
    kCenter = 0,
    kLeft = 1,
    kRight = 2,
};

/** @brief Initial map layout built from the imported 1:1 font tile table. */
enum class FontMapLayout : uint8_t {
    kSpecimenGrid = 0, /**< Wraps at `min(N, max(4, 40 / tileWidthChars))` columns and pads trailing cells with Space. */
    kSingleScrollerRow = 1, /**< Single horizontal `N x 1` strip. */
};

/** @brief Configuration driving Stage 1 rasterization and Stage 2 VIC-II conversion. */
struct FontImportOptions {
    State::CharacterMode characterMode = State::CHARACTER_MODE_HIRES;
    QString characters; /**< Non-empty ordered glyph list where tile `i` maps 1:1 to code point `i`. */
    int tileHeightChars = 4; /**< Clamped to `[1..State::MAX_TILE_HEIGHT]` (`8..256` px). */
    bool autoTileWidth = true; /**< Auto-compute tile width from the widest glyph ink plus padding. */
    int manualTileWidthChars = 4; /**< Manual tile width used when `autoTileWidth` is false, clamped to `[1..State::MAX_TILE_WIDTH]`. */
    int fontScalePercent = 100; /**< Clamped to `[50..120]`. Values above `100%` zoom tight ink and report clipping. */
    int paddingPx = 1; /**< Clamped to `[0..16]`. Symmetric inter-letter margin inside each tile in display pixels. */
    FontHorizontalAlignment alignment = FontHorizontalAlignment::kCenter;
    FontMapLayout mapLayout = FontMapLayout::kSpecimenGrid;
    bool antialias = true; /**< Uses grayscale AA and thresholding when true, or `QFont::NoAntialias` when false. */
    int threshold = 128; /**< Clamped to `[1..255]`. Sets the 1bpp binarization cut or 2bpp 4-shade ramp bias. */
    bool forceFitCharLimit = false; /**< Enables opt-in lossy merging through `vchar64::mergeItemsToBudget()`. */
    uint8_t backgroundColor = 0U; /**< `$D021` background color (also `VmxLo` in `Bitmap Hi-Res`). */
    uint8_t foregroundColor = 1U; /**< `$D800` or `VmxHi` color (Text Multicolor masks to `0..7` and sets `| 0x08`). */
    uint8_t multicolor1Color = 11U; /**< 2bpp shade 1 (`$D022` in Text Multicolor, `VmxHi` in Bitmap Multicolor). */
    uint8_t multicolor2Color = 12U; /**< 2bpp shade 2 (`$D023` in Text Multicolor, `VmxLo` in Bitmap Multicolor). */
    FontKerningAlgorithm kerningAlgorithm = FontKerningAlgorithm::kOptical; /**< Auto-kerning algorithm for Stage 1 and Stage 2. */
};

/** @brief Single rasterized glyph coverage bitmap produced by Stage 1. */
struct RasterizedGlyphBitmap {
    char32_t codePoint = 0;
    QImage coverage; /**< `QImage::Format_Grayscale8`, `(tileWidthChars * cellPixelWidth) x (tileHeightChars * 8)`. */
    bool clipped = false;
};

/** @brief Stage 1 output consumed by Stage 2 `convertRasterizedFontToState()`. */
struct RasterizedFontSet {
    int tileWidthChars = 1;
    int tileHeightChars = 1;
    int cellPixelWidth = 8; /**< `8` for Hi-Res / Bitmap Hi-Res, `4` for Multicolor / Bitmap Multicolor. */
    int autoTileWidthChars = 1;
    int resolvedPixelSize = 8;
    int clippedGlyphCount = 0;
    std::vector<RasterizedGlyphBitmap> glyphs;
    std::vector<int> nativeLeftBearingsPx; /**< Native left bearings in px (`0` for blank glyphs). Populated only for `kTrueType`. */
    std::vector<int> nativeAdvancesPx; /**< Shaped horizontal advances in px. Populated only for `kTrueType`. */
    std::vector<KerningPair> nativeKerningPairs; /**< Sorted native kerning pairs. Populated only for `kTrueType`. */
    bool nativePairSearchTruncated = false; /**< True when non-blank glyphs exceed `kMaxTrueTypePairGlyphs` (128). */
};

/** @brief Diagnostic counts, resolved dimensions, and char-budget status for UI feedback. */
struct FontImportStats {
    QSize tileSizeChars;
    QSize mapSizeTiles;
    int glyphCount = 0;
    int autoTileWidthChars = 1;
    int resolvedPixelSize = 8;
    int clippedGlyphCount = 0;
    int uniqueCharsBeforeMerge = 0;
    int finalCharCount = 0;
    int charLimit = 256;
    int mergedCharsCount = 0;
    bool exceededCharLimit = false;
    int kerningGlyphCount = 0;
    int kerningPairCount = 0;
    bool kerningPairSearchTruncated = false;
};

/** @brief Output of `convertRasterizedFontToState()` and `importFontToState()`. */
struct FontImportOutput {
    std::unique_ptr<State> state; /**< Always valid and bounded for live preview even when `exceededCharLimit` is `true`. */
    FontImportStats stats;
};

/** @brief Returns the ordered character string for `preset` (empty for `FontCharacterPreset::kCustom`). */
[[nodiscard]] QString fontPresetCharacters(FontCharacterPreset preset);

/**
 * @brief Stage 1: Rasterizes `options.characters` using `baseFont` into `Format_Grayscale8` coverage bitmaps.
 *
 * Requires an active `QGuiApplication` (invokes `QFontMetricsF` and `QPainter::drawText()`).
 * Rejects `CHARACTER_MODE_EXTENDED_COLOR` with `ErrorCode::UnsupportedFormat` and empty
 * `options.characters` with `ErrorCode::InvalidDimensions`.
 */
[[nodiscard]] Result<RasterizedFontSet> rasterizeFontGlyphs(
    const QFont& baseFont,
    const FontImportOptions& options);

/**
 * @brief Stage 2: Converts `rasterized` coverage bitmaps into an Arbitrary-tile `State`.
 *
 * Pure CPU and `QCoreApplication`-safe (zero `QGuiApplication` or `fontconfig` dependency).
 * Leaves `State::_loadedFilename` and `State::_savedFilename` empty so session restore and
 * `Save As...` never reference a `.ttf`/`.otf` path.
 */
[[nodiscard]] Result<FontImportOutput> convertRasterizedFontToState(
    const RasterizedFontSet& rasterized,
    const FontImportOptions& options);

/** @brief Convenience pipeline executing Stage 1 `rasterizeFontGlyphs()` then Stage 2 `convertRasterizedFontToState()`. */
[[nodiscard]] Result<FontImportOutput> importFontToState(
    const QFont& baseFont,
    const FontImportOptions& options);

} // namespace vchar64
