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

#ifndef VCHAR64_CORE_IMAGECONVERTER_H_
#define VCHAR64_CORE_IMAGECONVERTER_H_

// Headless RGB and Koala image-to-charset/tilemap conversion engine. Implements
// a display-server-free C64 VIC-II conversion pipeline supporting Hi-Res,
// Multicolor, Extended Color, Bitmap Hi-Res, and Bitmap Multicolor modes,
// arbitrary WxH tiles, pre-quantization color adjustments, alpha-matte
// compositing, cell-aware dithering, Koala Painter heuristics, exact
// deduplication, and opt-in O(U^2) lossy budget fitting.

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include "core/result.h"
#include "state.h"
#include "stateimport.h"

namespace vchar64 {

// Hard per-axis character limit bounding output `QImage` and `State`
// allocations.
inline constexpr int kMaxOutputCharsPerAxis = 512;
// Hard total character-grid cap (512x32 or 128x128 = 16,384 chars).
inline constexpr int kMaxOutputTotalChars = 16384;

// Target canvas scaling policy applied in Pass 0 before quantization.
enum class ImageScaleMode : uint8_t {
    // Unscaled source pixels snapped to character/tile grid multiples.
    kOriginal = 0,
    // Scales to 40x25 chars (320x200 display px; 160x200 native MC px if
    // `doubleWideSourcePixels` is true).
    kFitC64Screen = 1,
    // Scales to `customCharSize` chars (validated against output bounds).
    kCustomChars = 2,
};

// Spatial error diffusion or ordered threshold dithering mode.
enum class ImageDitherMode : uint8_t {
    kNone = 0,
    kFloydSteinberg = 1,
    kBayer2x2 = 2,
    kBayer4x4 = 3,
};

// Color proximity metric and Koala quantization strategy.
enum class ColorDistanceMetric : uint8_t {
    // Precomputed CIELAB Delta-E over active `Palette::getColor(0..15)`.
    kPerceptualLab = 0,
    // Redmean weighted RGB distance over active `Palette::getColor(0..15)`.
    kWeightedRgb = 1,
    // Rec. 709 luma ranking (or Koala luminance-order proximity on indexed
    // inputs).
    kLuminance = 2,
    // Koala 5-cycle artist palette proximity (quantizes RGB to C64 first on
    // `QImage` inputs).
    kPaletteCycle = 3,
    // Koala 11-mask neighbor propagation with proximity fallback (quantizes
    // RGB to C64 first on `QImage` inputs).
    kNeighbor = 4,
};

// Shared VIC-II background register (`$D021..$D024`) selection policy.
enum class RegisterSelectionMode : uint8_t {
    // Most frequent C64 colors overall across the cropped canvas.
    kAutoMostUsed = 0,
    // Prefers colors 8..15 for `$D021..$D023` so Color RAM retains 0..7 in
    // Multicolor mode.
    kAutoMostUsedHigh = 1,
    // Uses caller-supplied `manualBgColors` and `manualGlobalForeground`.
    kManual = 2,
};

// Pre-quantization RGB color adjustment parameters applied in Pass 0.
struct ImageColorAdjustments {
    // Additive lightness in [-100, +100] (% of 255).
    int brightness = 0;
    // Contrast in [-100, +100], mapped to [-255, +255] slope around 0.5.
    int contrast = 0;
    // Rec. 709 luma saturation interpolation in [-100, +100] (-100 = mono,
    // +100 = 2x).
    int saturation = 0;
    // Power curve exponent in [0.20, 3.00] over [0.0, 1.0].
    double gamma = 1.0;
};

// Complete parameter set driving `prepareSourcePreviewImage()`,
// `convertImageToState()`, and `convertIndexedToState()`.
struct ImageConversionOptions {
    State::CharacterMode characterMode = State::CHARACTER_MODE_MULTICOLOR;
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    // Clamped to `[1..State::MAX_TILE_WIDTH, 1..State::MAX_TILE_HEIGHT]`.
    QSize tileSize { 1, 1 };
    ImageScaleMode scaleMode = ImageScaleMode::kFitC64Screen;
    // Target char grid used when `scaleMode == ImageScaleMode::kCustomChars`.
    QSize customCharSize { 40, 25 };
    // Uses bilinear (`Qt::SmoothTransformation`) when true, or
    // nearest-neighbor when false.
    bool smoothScaling = false;
    // In MC / Bitmap MC: false = 8 display px/char (320x200), true = 4 native
    // px/char (160x200).
    bool doubleWideSourcePixels = false;
    // Empty = full canvas; non-empty = crop in char coords, intersected with
    // canvas bounds.
    QRect sourceCharRegion;
    // When true with `sourceCharRegion`, keeps the full map size and reserves
    // tile 0 as blank (`$D021`, or `alphaMatteColor` in Bitmap Hi-Res).
    bool preserveFullCanvasMap = false;
    ImageColorAdjustments adjustments { };
    ImageDitherMode ditherMode = ImageDitherMode::kNone;
    // Dither strength in [0, 100] percent.
    int ditherStrength = 100;
    ColorDistanceMetric colorMetric = ColorDistanceMetric::kPerceptualLab;
    RegisterSelectionMode registerMode = RegisterSelectionMode::kAutoMostUsed;
    // Manual `$D021..$D024` indices (0..15; in Bitmap `GLOBAL`, `[1]` = VmxHi
    // and `[2]` = VmxLo).
    std::array<uint8_t, 4> manualBgColors { 0U, 11U, 12U, 15U };
    // Manual global foreground index (0..15; Text Multicolor applies
    // `(fg & 0x07U) | 0x08U`; Bitmap Multicolor uses full 4-bit 0..15).
    uint8_t manualGlobalForeground = 1U;
    // Koala Color RAM heuristic preferring `< 8` (0..7) before proximity
    // mapping.
    bool preferLowForeground = false;
    // Active `Palette` index (0..15) used to composite transparent alpha.
    uint8_t alphaMatteColor = 0U;
    bool deduplicateChars = true;
    bool deduplicateTiles = true;
    // Opt-in weighted pixel merge down to `maxChars` (requires
    // `deduplicateChars`).
    bool forceFitCharLimit = false;
    // Clamped to `[1, State::ECM_CHAR_COUNT]` in ECM,
    // `[1, State::kMaxBitmapChars]` (1..4096) in Bitmap modes, and [1, 256]
    // otherwise.
    int maxChars = 256;
    // Opt-in tile merge down to `State::maxAllowedTiles(characterMode)` (1,024
    // Text/ECM, 4,096 Bitmap; requires `deduplicateTiles`).
    bool forceFitTileLimit = false;
    // Matches each 8x8 cell against a fixed 256-glyph C64 ROM charset (Text
    // Hi-Res, 1x1 tiles, per-cell `$D800` color).
    bool petsciiMode = false;
    // When `petsciiMode` is true, selects C64 ROM Lower/Upper instead of
    // Upper/Graphics.
    bool petsciiLowercase = false;
    // Optional 2,048-byte fixed charset override for `petsciiMode` (falls back
    // to bundled C64 ROM).
    std::vector<uint8_t> customFixedCharset;
};

// Row-major C64 color-index (0..15) bitmap buffer used by Koala and indexed
// conversion paths.
struct IndexedC64Image {
    int width = 0;
    int height = 0;
    // True for 160x200 Koala multicolor pixels (4 px/char).
    bool doubleWidePixels = false;
    // Row-major C64 color indices (0..15).
    std::vector<uint8_t> pixels;
};

// Diagnostic counts, resolved registers, and budget overflow flags returned
// alongside `State`.
struct ImageConversionStats {
    QSize mapSizeChars;
    QSize mapSizeTiles;
    int uniqueCharsBeforeMerge = 0;
    int finalCharCount = 0;
    int charLimit = 256;
    int mergedCharsCount = 0;
    int uniqueTilesBeforeMerge = 0;
    int finalTileCount = 0;
    int mergedTilesCount = 0;
    // Always valid 0..15 entries (`$D021..$D024`).
    std::array<uint8_t, 4> resolvedBgColors { };
    // Encoded with `| 0x08U` (8..15) in Text Multicolor mode, full 4-bit 0..15
    // otherwise (including Bitmap Multicolor).
    uint8_t resolvedGlobalForeground = 1U;
    bool exceededCharLimit = false;
    bool exceededTileLimit = false;
};

// Output of `convertImageToState()` and `convertIndexedToState()`.
struct ImageConversionOutput {
    // Always valid and bounded for live preview even when `exceeded*Limit` is
    // true.
    std::unique_ptr<State> state;
    ImageConversionStats stats;
};

// Unpacks a validated `StateImport::KoalaBitmap` (8,000-byte bitmap and
// 1,000-byte screen/color RAM) into a 160x200 row-major `IndexedC64Image`
// (32,000 entries in 0..15) with `doubleWidePixels = true`. Maps 2-bit-per-pixel
// MSB-first pairs (`00` -> `backgroundColor`, `01` -> upper `screenRam` nibble,
// `10` -> lower `screenRam` nibble, `11` -> low `colorRam` nibble).
[[nodiscard]] IndexedC64Image decodeKoalaToIndexed(const StateImport::KoalaBitmap& koala);

// Produces the scaled, alpha-matted, color-adjusted source preview `QImage`
// matching Pass 0 of `convertImageToState()`. Returned dimensions equal
// `(charsW * cellPxW) x (charsH * 8)` with `devicePixelRatio == 1.0`, ensuring
// left-pane character grids and `sourceCharRegion` selection coordinates align
// 1:1 with conversion. Returns a `QImage::Format_ARGB32` canvas, or
// `ErrorCode::InvalidDimensions` if source or target bounds are invalid.
[[nodiscard]] Result<QImage> prepareSourcePreviewImage(
    const QImage& source,
    const ImageConversionOptions& options);

// Rasterizes an `IndexedC64Image` (0..15) with positive dimensions
// (`<= kMaxOutputCharsPerAxis * 8`) and matching `pixels.size()` into a
// straight `QImage::Format_ARGB32` preview image (`devicePixelRatio == 1.0`)
// using the active `Palette`, or returns `ErrorCode::InvalidDimensions` on
// invalid input.
[[nodiscard]] Result<QImage> renderIndexedPreviewImage(const IndexedC64Image& indexed);

// Converts a non-null RGB/RGBA `QImage` with positive dimensions into a
// `TILE_LAYOUT_ARBITRARY` `State` and conversion statistics, storing optional
// `documentName` directly on the resulting `State`.
//
// Enforces C64 VIC-II hardware encodings: Text Multicolor `colorMap()`,
// `tileColors()`, and `PEN_FOREGROUND` carry bit 3 (`| 0x08U`, range 8..15);
// Extended Color Mode `tileTable()` entries pack the 2-bit background bank
// (`0xC0`) with the 0..63 physical glyph index (`0x3F`); Bitmap Hi-Res packs
// per-region `(VmxHi << 4) | VmxLo` into Screen RAM planes; and Bitmap
// Multicolor packs `(VmxHi << 4) | VmxLo` alongside full 4-bit (0..15) `CmxLo`
// Color RAM. When `preserveFullCanvasMap` is true with `sourceCharRegion`,
// full map dimensions are preserved and unselected tiles remain blank tile 0.
// Returns a valid `ImageConversionOutput` (clamped if limits are exceeded
// without `forceFit*`), or `ErrorCode::InvalidDimensions`.
[[nodiscard]] Result<ImageConversionOutput> convertImageToState(
    const QImage& source,
    const ImageConversionOptions& options,
    const QString& documentName = { });

// Converts a C64 color-indexed `IndexedC64Image` (0..15, such as a decoded
// Koala bitmap) with positive dimensions and matching `pixels.size()` into a
// `TILE_LAYOUT_ARBITRARY` `State`, storing optional `documentName` on the
// resulting `State`. Supports native 4x8 double-wide pixels
// (`indexed.doubleWidePixels || options.doubleWideSourcePixels`), Koala Color
// RAM heuristics (`kLuminance`, `kPaletteCycle`, `kNeighbor`), and all
// `ImageConversionOptions` invariants (`| 0x08U` Multicolor bit 3, `0xC0` ECM
// banks, and `preserveFullCanvasMap`). Returns a valid `ImageConversionOutput`,
// or `ErrorCode::InvalidDimensions` when bounds or buffer size fail validation.
[[nodiscard]] Result<ImageConversionOutput> convertIndexedToState(
    const IndexedC64Image& indexed,
    const ImageConversionOptions& options,
    const QString& documentName = { });

} // namespace vchar64

#endif // VCHAR64_CORE_IMAGECONVERTER_H_
