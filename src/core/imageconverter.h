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
 * @file imageconverter.h
 * @brief Headless RGB/Koala image-to-charset/tilemap conversion engine (`vchar64_core`).
 *
 * Implements a pure display-server-free C64 VIC-II conversion pipeline supporting
 * Hi-Res, Multicolor, Extended Color, Bitmap Hi-Res, and Bitmap Multicolor modes,
 * arbitrary `WxH` tiles, pre-quantization color adjustments, alpha-matte compositing,
 * cell-aware dithering, Koala Painter heuristics, exact deduplication, and opt-in
 * `O(U^2)` lossy budget fitting.
 */

#pragma once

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

/** @brief Hard per-axis character limit bounding output `QImage` / `State` allocations. */
inline constexpr int kMaxOutputCharsPerAxis = 512;
/** @brief Hard total character-grid cap (`512x32` or `128x128` = `16,384` chars). */
inline constexpr int kMaxOutputTotalChars = 16384;

/** @brief Target canvas scaling policy applied in Pass 0 before quantization. */
enum class ImageScaleMode : uint8_t {
    kOriginal = 0, /**< Unscaled source pixels snapped to character/tile grid multiples. */
    kFitC64Screen = 1, /**< Scale to `40x25` chars (`320x200` display px; `160x200` native MC px if `doubleWideSourcePixels`). */
    kCustomChars = 2, /**< Scale to `customCharSize` chars (validated against output bounds). */
};

/** @brief Spatial error diffusion or ordered threshold dithering mode. */
enum class ImageDitherMode : uint8_t {
    kNone = 0,
    kFloydSteinberg = 1,
    kBayer2x2 = 2,
    kBayer4x4 = 3,
};

/** @brief Color proximity metric and Koala quantization strategy. */
enum class ColorDistanceMetric : uint8_t {
    kPerceptualLab = 0, /**< Precomputed CIELAB Delta-E over active `Palette::getColor(0..15)`. */
    kWeightedRgb = 1, /**< Redmean weighted RGB distance over active `Palette::getColor(0..15)`. */
    kLuminance = 2, /**< Rec. 709 luma ranking (or Koala luminance-order proximity on indexed inputs). */
    kPaletteCycle = 3, /**< Koala 5-cycle artist palette proximity (quantizes RGB->C64 first on `QImage`). */
    kNeighbor = 4, /**< Koala 11-mask neighbor propagation + proximity fallback (quantizes RGB->C64 first on `QImage`). */
};

/** @brief Shared VIC-II background register (`$D021`–`$D024`) selection policy. */
enum class RegisterSelectionMode : uint8_t {
    kAutoMostUsed = 0, /**< Most frequent C64 colors overall across cropped canvas. */
    kAutoMostUsedHigh = 1, /**< Prefer colors `8..15` for `$D021`–`$D023` so Color RAM retains `0..7` in Multicolor. */
    kManual = 2, /**< Use caller-supplied `manualBgColors` and `manualGlobalForeground`. */
};

/** @brief Pre-quantization RGB color adjustment parameters applied in Pass 0. */
struct ImageColorAdjustments {
    int brightness = 0; /**< `[-100, +100]` additive lightness (% of 255). */
    int contrast = 0; /**< `[-100, +100]` mapped to `[-255, +255]` slope around `0.5` midpoint. */
    int saturation = 0; /**< `[-100, +100]` Rec. 709 luma saturation interpolation (`-100` = mono, `+100` = 2x). */
    double gamma = 1.0; /**< `[0.20, 3.00]` power curve in `[0.0, 1.0]`. */
};

/** @brief Complete parameter set driving `prepareSourcePreviewImage()`, `convertImageToState()`, and `convertIndexedToState()`. */
struct ImageConversionOptions {
    State::CharacterMode characterMode = State::CHARACTER_MODE_MULTICOLOR;
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    QSize tileSize { 1, 1 }; /**< Clamped `[1..State::MAX_TILE_WIDTH, 1..State::MAX_TILE_HEIGHT]`. */
    ImageScaleMode scaleMode = ImageScaleMode::kFitC64Screen;
    QSize customCharSize { 40, 25 }; /**< Target char grid used when `scaleMode == ImageScaleMode::kCustomChars`. */
    bool smoothScaling = false; /**< `true` for bilinear (`Qt::SmoothTransformation`); `false` for nearest-neighbor. */
    bool doubleWideSourcePixels = false; /**< In MC / Bitmap MC: `false` = 8 display px/char (`320x200`), `true` = 4 native px/char (`160x200`). */
    QRect sourceCharRegion; /**< Empty = full canvas; non-empty = crop in char coords, intersected with canvas bounds. */
    bool preserveFullCanvasMap = false; /**< When `true` with `sourceCharRegion`, keeps full map size and reserves tile `0` as blank (`$D021` or `alphaMatteColor` in `Bitmap_HR`). */
    ImageColorAdjustments adjustments { };
    ImageDitherMode ditherMode = ImageDitherMode::kNone;
    int ditherStrength = 100; /**< `[0, 100]` %. */
    ColorDistanceMetric colorMetric = ColorDistanceMetric::kPerceptualLab;
    RegisterSelectionMode registerMode = RegisterSelectionMode::kAutoMostUsed;
    std::array<uint8_t, 4> manualBgColors { 0U, 11U, 12U, 15U }; /**< Manual `$D021`–`$D024` indices (`0..15`; in Bitmap `GLOBAL`, `[1]` = `VmxHi`, `[2]` = `VmxLo`). */
    uint8_t manualGlobalForeground = 1U; /**< Manual global foreground index (`0..15`; Text Multicolor applies `(fg & 0x07U) | 0x08U`; Bitmap Multicolor uses full 4-bit `0..15`). */
    bool preferLowForeground = false; /**< Koala Color RAM heuristic: prefer `< 8` (`0..7`) before proximity mapping. */
    uint8_t alphaMatteColor = 0U; /**< Active `Palette` index (`0..15`) used to composite transparent alpha. */
    bool deduplicateChars = true;
    bool deduplicateTiles = true;
    bool forceFitCharLimit = false; /**< Opt-in weighted pixel merge down to `maxChars` (requires `deduplicateChars`). */
    int maxChars = 256; /**< Clamped `[1, State::ECM_CHAR_COUNT]` in ECM, `[1, State::kMaxBitmapChars]` (`[1, 4096]`) in Bitmap modes, `[1, 256]` otherwise. */
    bool forceFitTileLimit = false; /**< Opt-in tile merge down to `State::maxAllowedTiles(characterMode)` (`1,024` Text/ECM, `4,096` Bitmap; requires `deduplicateTiles`). */
    bool petsciiMode = false; /**< Match each 8x8 cell against a fixed 256-glyph C64 ROM charset (Text Hi-Res, 1x1 tiles, per-cell `$D800` color). */
    bool petsciiLowercase = false; /**< When `petsciiMode` is true, select C64 ROM Lower/Upper instead of Upper/Graphics. */
    std::vector<uint8_t> customFixedCharset; /**< Optional 2,048-byte fixed charset override for `petsciiMode` (falls back to bundled C64 ROM). */
};

/** @brief Row-major C64 color-index (`0..15`) bitmap buffer used by Koala and indexed conversion paths. */
struct IndexedC64Image {
    int width = 0;
    int height = 0;
    bool doubleWidePixels = false; /**< `true` for `160x200` Koala multicolor pixels (`4 px/char`). */
    std::vector<uint8_t> pixels; /**< Row-major C64 indices (`0..15`). */
};

/** @brief Diagnostic counts, resolved registers, and budget overflow flags returned alongside `State`. */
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
    std::array<uint8_t, 4> resolvedBgColors { }; /**< Always valid `0..15` entries (`$D021`–`$D024`). */
    uint8_t resolvedGlobalForeground = 1U; /**< Encoded with `| 0x08U` (`8..15`) in Text Multicolor mode, full 4-bit `0..15` otherwise (including Bitmap Multicolor). */
    bool exceededCharLimit = false;
    bool exceededTileLimit = false;
};

/** @brief Output of `convertImageToState()` / `convertIndexedToState()`. */
struct ImageConversionOutput {
    std::unique_ptr<State> state; /**< Always valid & bounded for live preview even when `exceeded*Limit` is `true`. */
    ImageConversionStats stats;
};

/**
 * @brief Unpacks a validated `StateImport::KoalaBitmap` into a `160x200` `IndexedC64Image`.
 *
 * Maps 2-bit-per-pixel MSB-first bitmap pairs (`00` -> `backgroundColor`, `01` -> upper
 * `screenRam` nibble, `10` -> lower `screenRam` nibble, `11` -> low `colorRam` nibble)
 * and sets `doubleWidePixels = true`.
 *
 * @param koala Validated Koala Painter bitmap (`8000`-byte bitmap, `1000`-byte screen/color RAM).
 * @return `160x200` row-major indexed image (`32,000` entries in `0..15`).
 */
[[nodiscard]] IndexedC64Image decodeKoalaToIndexed(const StateImport::KoalaBitmap& koala);

/**
 * @brief Produces the scaled, alpha-matted, color-adjusted source preview `QImage` matching Pass 0 of `convertImageToState()`.
 *
 * Returned dimensions equal `(charsW * cellPxW) x (charsH * 8)` with `devicePixelRatio == 1.0`,
 * ensuring left-pane character grids and `sourceCharRegion` selection coordinates align 1:1 with conversion.
 *
 * @param source Source RGB/RGBA `QImage` (non-null with positive dimensions).
 * @param options Conversion options controlling scaling, alpha matte color, and color adjustments.
 * @return `QImage::Format_ARGB32` canvas, or `ErrorCode::InvalidDimensions` if source or target bounds are invalid.
 */
[[nodiscard]] Result<QImage> prepareSourcePreviewImage(
    const QImage& source,
    const ImageConversionOptions& options);

/**
 * @brief Rasterizes an `IndexedC64Image` (`0..15`) into a `QImage::Format_ARGB32` using the active `Palette`.
 * @param indexed Indexed image with positive dimensions (`<= kMaxOutputCharsPerAxis * 8`) and matching `pixels.size()`.
 * @return Straight `ARGB32` preview image (`devicePixelRatio == 1.0`), or `ErrorCode::InvalidDimensions` on invalid input.
 */
[[nodiscard]] Result<QImage> renderIndexedPreviewImage(const IndexedC64Image& indexed);

/**
 * @brief Converts an arbitrary RGB/RGBA `QImage` into a `TILE_LAYOUT_ARBITRARY` `State` and conversion statistics.
 *
 * Enforces C64 VIC-II hardware encodings: Text Multicolor `colorMap()`, `tileColors()`, and
 * `PEN_FOREGROUND` carry bit-3 (`| 0x08U`, range `8..15`), Extended Color Mode `tileTable()`
 * entries pack the 2-bit background bank (`0xC0`) with the `0..63` physical glyph index (`0x3F`),
 * Bitmap Hi-Res packs per-region `(VmxHi << 4) | VmxLo` into Screen RAM planes, and Bitmap
 * Multicolor packs `(VmxHi << 4) | VmxLo` alongside full 4-bit (`0..15`) `CmxLo` Color RAM.
 * When `preserveFullCanvasMap` is `true` with `sourceCharRegion`, full map dimensions are
 * preserved and unselected tiles remain blank tile `0`.
 *
 * @param source Source RGB/RGBA `QImage` (non-null with positive dimensions).
 * @param options Conversion parameters (mode, scaling, crop, adjustments, dither, and budgets).
 * @param documentName Optional filename stored directly on the resulting `State`.
 * @return Valid `ImageConversionOutput` (clamped if limits are exceeded without `forceFit*`), or `ErrorCode::InvalidDimensions`.
 */
[[nodiscard]] Result<ImageConversionOutput> convertImageToState(
    const QImage& source,
    const ImageConversionOptions& options,
    const QString& documentName = { });

/**
 * @brief Converts a C64 color-indexed `IndexedC64Image` (such as a decoded Koala bitmap) into a `TILE_LAYOUT_ARBITRARY` `State`.
 *
 * Supports native `4x8` double-wide pixels (`indexed.doubleWidePixels || options.doubleWideSourcePixels`),
 * Koala Color RAM heuristics (`kLuminance`, `kPaletteCycle`, `kNeighbor`), and all `ImageConversionOptions`
 * invariants (`| 0x08U` Multicolor bit-3, `0xC0` ECM banks, and `preserveFullCanvasMap`).
 *
 * @param indexed Row-major C64 color-index (`0..15`) image with positive dimensions and matching `pixels.size()`.
 * @param options Conversion parameters controlling mode, foreground sharing, crop, and budgets.
 * @param documentName Optional filename stored directly on the resulting `State`.
 * @return Valid `ImageConversionOutput`, or `ErrorCode::InvalidDimensions` when bounds or buffer size fail validation.
 */
[[nodiscard]] Result<ImageConversionOutput> convertIndexedToState(
    const IndexedC64Image& indexed,
    const ImageConversionOptions& options,
    const QString& documentName = { });

} // namespace vchar64
