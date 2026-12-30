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

#include "core/imageconverter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QIODevice>
#include <QImage>
#include <QRect>
#include <QRgb>
#include <QSize>
#include <QString>
#include <Qt>

#include "core/budgetmerger.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"

// Expands `Q_INIT_RESOURCE` at global scope so `qInitResources_petscii_roms`
// resolves in the global namespace rather than an unnamed or project namespace.
inline void InitPetsciiRomsResource()
{
    Q_INIT_RESOURCE(petscii_roms);
}

namespace {

// Ensures bundled C64 PETSCII ROM resources compiled into static `vchar64_core`
// are registered once per process before opening `:/res/c64-chargen-*.bin`.
void EnsurePetsciiRomsRegistered()
{
    static const bool kRegistered = []() {
        InitPetsciiRomsResource();
        return true;
    }();
    static_cast<void>(kRegistered);
}

constexpr int kColorCount = Palette::kColorCount;
constexpr int kKoalaWidth = 160;
constexpr int kKoalaHeight = 200;
constexpr int kKoalaColumns = 40;
constexpr int kKoalaRows = 25;
constexpr int kPreClusterCharThreshold = 1024;
constexpr int kPreClusterTileThreshold = 1280;
// Sentinel weight exceeding any valid map placement count (<= 65536 * 64) so reserved
// blank glyphs/tiles around cropped full-canvas maps never merge into non-blank entries.
constexpr int kReservedBlankWeight = 100000000;
constexpr unsigned int kColorNibbleMask = 0x0FU;
constexpr unsigned int kMulticolorColorMask = 0x07U;
constexpr unsigned int kMulticolorBit3Flag = 0x08U;
constexpr unsigned int kEcmPhysicalMask = 0x3FU;
constexpr unsigned int kEcmBankMask = 0xC0U;

constexpr std::array<std::array<int, 2>, 8> kNeighborOffsets = { {
    { -1, 1 },
    { 0, 1 },
    { 1, 1 },
    { -1, 0 },
    { 1, 0 },
    { -1, -1 },
    { 0, -1 },
    { 1, -1 },
} };

constexpr std::array<uint8_t, 11> kNeighborMasks = {
    0xFFU,
    0x5AU,
    0xA5U,
    0x18U,
    0x42U,
    0x81U,
    0x24U,
    0x40U,
    0x10U,
    0x08U,
    0x02U,
};

constexpr std::array<int, kColorCount> kLuminanceOrder = {
    0x01,
    0x0D,
    0x07,
    0x03,
    0x0F,
    0x05,
    0x0A,
    0x0E,
    0x0C,
    0x08,
    0x04,
    0x02,
    0x0B,
    0x09,
    0x06,
    0x00,
};

constexpr std::array<int, 9> kCycle1 = { 0, 6, 11, 4, 14, 5, 3, 13, 1 };
constexpr std::array<int, 8> kCycle2 = { 0, 9, 2, 8, 12, 10, 15, 1 };
constexpr std::array<int, 5> kCycle3 = { 0, 6, 12, 15, 1 };
constexpr std::array<int, 7> kCycle4 = { 9, 6, 8, 12, 10, 15, 13 };
constexpr std::array<int, 9> kCycle5 = { 0, 6, 2, 4, 14, 5, 3, 7, 1 };

struct PaletteCycle {
    const int* colors;
    int length;
};

constexpr std::array<PaletteCycle, 5> kPaletteCycles = { {
    { kCycle1.data(), static_cast<int>(kCycle1.size()) },
    { kCycle2.data(), static_cast<int>(kCycle2.size()) },
    { kCycle3.data(), static_cast<int>(kCycle3.size()) },
    { kCycle4.data(), static_cast<int>(kCycle4.size()) },
    { kCycle5.data(), static_cast<int>(kCycle5.size()) },
} };

constexpr std::array<std::array<int, 2>, 2> kBayer2x2 = { {
    { 0, 2 },
    { 3, 1 },
} };

constexpr std::array<std::array<int, 4>, 4> kBayer4x4 = { {
    { 0, 8, 2, 10 },
    { 12, 4, 14, 6 },
    { 3, 11, 1, 9 },
    { 15, 7, 13, 5 },
} };

struct LabColor {
    double l = 0.0;
    double a = 0.0;
    double b = 0.0;
};

struct RgbPixel {
    uint8_t r = 0U;
    uint8_t g = 0U;
    uint8_t b = 0U;
};

struct FloatRgb {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
};

struct PaletteInfo {
    std::array<RgbPixel, kColorCount> rgb { };
    std::array<LabColor, kColorCount> lab { };
    std::array<double, kColorCount> luma { };
    std::array<std::array<double, kColorCount>, kColorCount> lab_distance_sq { };
};

struct TargetCanvasGeometry {
    int chars_width = 0;
    int chars_height = 0;
    int cell_pixel_width = 8;
    int pixel_width = 0;
    int pixel_height = 0;
};

struct EcmBankChoice {
    int bank = 0;
    double error = 0.0;
};

struct BitmapHiResPair {
    uint8_t vmx_lo = 0U;
    uint8_t vmx_hi = 1U;
};

struct BitmapMulticolorTriplet {
    uint8_t vmx_hi = 1U;
    uint8_t vmx_lo = 2U;
    uint8_t cmx_lo = 3U;
};

struct SolvedPlacement {
    bool active = false;
    uint8_t foreground = 1U;
    uint8_t screen_color = State::kDefaultScreenColor;
    std::vector<uint8_t> sub_banks;
    std::vector<State::CharGlyph> sub_glyphs;
    std::vector<uint16_t> sub_physical_chars;
};

struct UniqueGlyphEntry {
    State::CharGlyph glyph { };
    int weight = 0;
    std::array<int, kColorCount> multicolor_fg_histogram { };
    std::array<int, kColorCount> vmx_hi_histogram { };
    std::array<int, kColorCount> vmx_lo_histogram { };
    uint8_t representative_fg = 0U;
    uint8_t representative_screen_color = State::kDefaultScreenColor;
};

struct UniqueTileEntry {
    std::vector<uint16_t> row_chars;
    uint8_t gated_color = State::TILE_COLORS_DEFAULT;
    uint8_t gated_screen_color = State::kDefaultScreenColor;
    uint8_t visual_foreground = 1U;
    uint8_t visual_screen_color = State::kDefaultScreenColor;
    int weight = 0;
};

struct SampleGrid {
    const std::vector<RgbPixel>& sample_rgb;
    const std::vector<LabColor>* sample_lab = nullptr;
    const std::vector<uint8_t>* sample_indices = nullptr;
    int chars_width = 0;
    int chars_height = 0;
    int cell_pixel_width = 8;
    int grid_width = 0;
    QRect crop_rect;
    int origin_char_x = 0;
    int origin_char_y = 0;
    int map_width = 0;
    int map_height = 0;
    int tile_width = 1;
    int tile_height = 1;
    bool is_multicolor_geometry = false;
    bool is_text_multicolor = false;
    bool is_ecm = false;
    bool is_bitmap_hires = false;
    bool is_bitmap_multicolor = false;
    bool is_bitmap = false;
    uint8_t alpha_matte_color = 0U;
    const PaletteInfo& palette;
    vchar64::ColorDistanceMetric rgb_metric = vchar64::ColorDistanceMetric::kPerceptualLab;

    [[nodiscard]] bool IsCellInsideCrop(int char_x, int char_y) const noexcept
    {
        return char_x >= crop_rect.x()
            && char_x < (crop_rect.x() + crop_rect.width())
            && char_y >= crop_rect.y()
            && char_y < (crop_rect.y() + crop_rect.height());
    }

    [[nodiscard]] RgbPixel ReadRgb(int char_x, int char_y, int local_x, int local_y) const noexcept
    {
        if (char_x < 0 || char_x >= chars_width || char_y < 0 || char_y >= chars_height) {
            return palette.rgb[static_cast<size_t>(alpha_matte_color & kColorNibbleMask)];
        }
        const int pixel_y = (char_y * 8) + local_y;
        const int pixel_x = (char_x * cell_pixel_width) + local_x;
        return sample_rgb[static_cast<size_t>((pixel_y * grid_width) + pixel_x)];
    }

    [[nodiscard]] const LabColor* ReadLab(int char_x, int char_y, int local_x, int local_y) const noexcept
    {
        if (sample_lab == nullptr) {
            return nullptr;
        }
        if (char_x < 0 || char_x >= chars_width || char_y < 0 || char_y >= chars_height) {
            return &palette.lab[static_cast<size_t>(alpha_matte_color & kColorNibbleMask)];
        }
        const int pixel_y = (char_y * 8) + local_y;
        const int pixel_x = (char_x * cell_pixel_width) + local_x;
        return &(*sample_lab)[static_cast<size_t>((pixel_y * grid_width) + pixel_x)];
    }

    [[nodiscard]] uint8_t ReadColorIndex(int char_x, int char_y, int local_x, int local_y) const noexcept
    {
        if (sample_indices == nullptr || char_x < 0 || char_x >= chars_width || char_y < 0 || char_y >= chars_height) {
            return static_cast<uint8_t>(alpha_matte_color & kColorNibbleMask);
        }
        const int pixel_y = (char_y * 8) + local_y;
        const int pixel_x = (char_x * cell_pixel_width) + local_x;
        return (*sample_indices)[static_cast<size_t>((pixel_y * grid_width) + pixel_x)];
    }
};

// Returns the cached 256-entry sRGB-to-linear transfer lookup table.
[[nodiscard]] const std::array<double, 256>& GetSrgbLinearLut() noexcept
{
    static const std::array<double, 256> kLut = []() {
        std::array<double, 256> lut { };
        for (size_t i = 0U; i < lut.size(); ++i) {
            const double normalized = static_cast<double>(i) / 255.0;
            lut[i] = (normalized <= 0.04045)
                ? (normalized / 12.92)
                : std::pow((normalized + 0.055) / 1.055, 2.4);
        }
        return lut;
    }();
    return kLut;
}

// Converts an 8-bit sRGB channel value to linear light intensity in `[0.0, 1.0]`.
[[nodiscard]] double SrgbChannelToLinear(uint8_t channel) noexcept
{
    return GetSrgbLinearLut()[static_cast<size_t>(channel)];
}

// Applies the CIE 1976 cube-root transfer function for XYZ-to-Lab conversion.
[[nodiscard]] double LabPivot(double value) noexcept
{
    if (value > 0.008856) {
        return std::cbrt(value);
    }
    return (7.787 * value) + (16.0 / 116.0);
}

// Converts an 8-bit sRGB triple to D65 CIELAB coordinates.
[[nodiscard]] LabColor RgbToLab(uint8_t red, uint8_t green, uint8_t blue) noexcept
{
    const double red_linear = SrgbChannelToLinear(red);
    const double green_linear = SrgbChannelToLinear(green);
    const double blue_linear = SrgbChannelToLinear(blue);

    const double xyz_x = (0.4124564 * red_linear) + (0.3575761 * green_linear) + (0.1804375 * blue_linear);
    const double xyz_y = (0.2126729 * red_linear) + (0.7151522 * green_linear) + (0.0721750 * blue_linear);
    const double xyz_z = (0.0193339 * red_linear) + (0.1191920 * green_linear) + (0.9503041 * blue_linear);

    const double fx = LabPivot(xyz_x / 0.95047);
    const double fy = LabPivot(xyz_y / 1.00000);
    const double fz = LabPivot(xyz_z / 1.08883);

    return LabColor {
        (116.0 * fy) - 16.0,
        500.0 * (fx - fy),
        200.0 * (fy - fz),
    };
}

// Returns the Rec. 709 relative luma of an 8-bit RGB triple in `[0.0, 255.0]`.
[[nodiscard]] double ComputeRec709Luma(uint8_t red, uint8_t green, uint8_t blue) noexcept
{
    return (0.2126 * static_cast<double>(red))
        + (0.7152 * static_cast<double>(green))
        + (0.0722 * static_cast<double>(blue));
}

// Precomputes RGB, CIELAB, luma, and pairwise squared CIELAB distance tables
// for the currently active 16-color C64 palette.
[[nodiscard]] PaletteInfo BuildActivePaletteInfo()
{
    PaletteInfo info;
    for (int color_index = 0; color_index < kColorCount; ++color_index) {
        const QColor color = Palette::getColor(color_index);
        const uint8_t red = static_cast<uint8_t>(color.red());
        const uint8_t green = static_cast<uint8_t>(color.green());
        const uint8_t blue = static_cast<uint8_t>(color.blue());
        const size_t slot = static_cast<size_t>(color_index);
        info.rgb[slot] = RgbPixel { red, green, blue };
        info.lab[slot] = RgbToLab(red, green, blue);
        info.luma[slot] = ComputeRec709Luma(red, green, blue);
    }

    for (int row = 0; row < kColorCount; ++row) {
        for (int col = 0; col < kColorCount; ++col) {
            const LabColor& lab_row = info.lab[static_cast<size_t>(row)];
            const LabColor& lab_col = info.lab[static_cast<size_t>(col)];
            const double delta_l = lab_row.l - lab_col.l;
            const double delta_a = lab_row.a - lab_col.a;
            const double delta_b = lab_row.b - lab_col.b;
            info.lab_distance_sq[static_cast<size_t>(row)][static_cast<size_t>(col)] = (delta_l * delta_l)
                + (delta_a * delta_a)
                + (delta_b * delta_b);
        }
    }
    return info;
}

// Returns the squared perceptual CIELAB, redmean RGB, or luma distance between
// `pixel` and active C64 palette color `palette_index`.
[[nodiscard]] double ComputeColorDistance(
    const RgbPixel& pixel,
    int palette_index,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric,
    const LabColor* cached_pixel_lab = nullptr) noexcept
{
    const size_t slot = static_cast<size_t>(static_cast<unsigned int>(palette_index) & kColorNibbleMask);
    const RgbPixel& palette_rgb = palette.rgb[slot];

    if (metric == vchar64::ColorDistanceMetric::kLuminance) {
        const double diff = ComputeRec709Luma(pixel.r, pixel.g, pixel.b) - palette.luma[slot];
        return diff * diff;
    }

    if (metric == vchar64::ColorDistanceMetric::kWeightedRgb) {
        const double delta_r = static_cast<double>(pixel.r) - static_cast<double>(palette_rgb.r);
        const double delta_g = static_cast<double>(pixel.g) - static_cast<double>(palette_rgb.g);
        const double delta_b = static_cast<double>(pixel.b) - static_cast<double>(palette_rgb.b);
        const double red_mean = 0.5 * (static_cast<double>(pixel.r) + static_cast<double>(palette_rgb.r));
        return ((2.0 + (red_mean / 256.0)) * delta_r * delta_r)
            + (4.0 * delta_g * delta_g)
            + ((2.0 + ((255.0 - red_mean) / 256.0)) * delta_b * delta_b);
    }

    const LabColor pixel_lab = (cached_pixel_lab != nullptr)
        ? *cached_pixel_lab
        : RgbToLab(pixel.r, pixel.g, pixel.b);
    const LabColor& palette_lab = palette.lab[slot];
    const double delta_l = pixel_lab.l - palette_lab.l;
    const double delta_a = pixel_lab.a - palette_lab.a;
    const double delta_b = pixel_lab.b - palette_lab.b;
    return (delta_l * delta_l) + (delta_a * delta_a) + (delta_b * delta_b);
}

// Returns the active C64 palette index (0..15) closest to `pixel` under `metric`,
// reusing `cached_pixel_lab` when non-null to skip redundant CIELAB conversion.
[[nodiscard]] uint8_t FindClosestPaletteColor(
    const RgbPixel& pixel,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric,
    const LabColor* cached_pixel_lab = nullptr) noexcept
{
    const vchar64::ColorDistanceMetric effective_metric = (metric == vchar64::ColorDistanceMetric::kPaletteCycle
                                                              || metric == vchar64::ColorDistanceMetric::kNeighbor)
        ? vchar64::ColorDistanceMetric::kPerceptualLab
        : metric;

    LabColor pixel_lab { };
    const LabColor* lab_ptr = cached_pixel_lab;
    if (lab_ptr == nullptr && effective_metric == vchar64::ColorDistanceMetric::kPerceptualLab) {
        pixel_lab = RgbToLab(pixel.r, pixel.g, pixel.b);
        lab_ptr = &pixel_lab;
    }

    int best_index = 0;
    double best_distance = std::numeric_limits<double>::max();
    for (int color_index = 0; color_index < kColorCount; ++color_index) {
        const double distance = ComputeColorDistance(pixel, color_index, palette, effective_metric, lab_ptr);
        if (distance < best_distance) {
            best_distance = distance;
            best_index = color_index;
        }
    }
    return static_cast<uint8_t>(best_index);
}

// Computes the target character grid and pixel dimensions for Pass 0 and validates
// both against kMaxOutputCharsPerAxis and kMaxOutputTotalChars.
[[nodiscard]] vchar64::Result<TargetCanvasGeometry> ComputeTargetCharCanvas(
    const QSize& source_size,
    const vchar64::ImageConversionOptions& options)
{
    if (source_size.width() <= 0 || source_size.height() <= 0) {
        return vchar64::Result<TargetCanvasGeometry>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Source image has invalid dimensions"));
    }

    const bool is_multicolor_geometry = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const int cell_pixel_width = (is_multicolor_geometry && options.doubleWideSourcePixels) ? 4 : 8;
    constexpr int kCellPixelHeight = 8;

    int64_t chars_width_i64 = 0;
    int64_t chars_height_i64 = 0;
    switch (options.scaleMode) {
    case vchar64::ImageScaleMode::kOriginal:
        chars_width_i64 = std::max<int64_t>(
            1,
            (static_cast<int64_t>(source_size.width()) + static_cast<int64_t>(cell_pixel_width) - 1)
                / static_cast<int64_t>(cell_pixel_width));
        chars_height_i64 = std::max<int64_t>(
            1,
            (static_cast<int64_t>(source_size.height()) + static_cast<int64_t>(kCellPixelHeight) - 1)
                / static_cast<int64_t>(kCellPixelHeight));
        break;
    case vchar64::ImageScaleMode::kFitC64Screen:
        chars_width_i64 = 40;
        chars_height_i64 = 25;
        break;
    case vchar64::ImageScaleMode::kCustomChars:
        if (options.customCharSize.width() <= 0 || options.customCharSize.height() <= 0) {
            return vchar64::Result<TargetCanvasGeometry>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Custom character dimensions must be positive"));
        }
        chars_width_i64 = static_cast<int64_t>(options.customCharSize.width());
        chars_height_i64 = static_cast<int64_t>(options.customCharSize.height());
        break;
    default:
        return vchar64::Result<TargetCanvasGeometry>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Unsupported image scale mode"));
    }

    if (chars_width_i64 > static_cast<int64_t>(vchar64::kMaxOutputCharsPerAxis)
        || chars_height_i64 > static_cast<int64_t>(vchar64::kMaxOutputCharsPerAxis)
        || (chars_width_i64 * chars_height_i64) > static_cast<int64_t>(vchar64::kMaxOutputTotalChars)) {
        return vchar64::Result<TargetCanvasGeometry>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Target canvas (%1x%2 chars) exceeds maximum bounds (%3 chars/axis, %4 total)")
                .arg(chars_width_i64)
                .arg(chars_height_i64)
                .arg(vchar64::kMaxOutputCharsPerAxis)
                .arg(vchar64::kMaxOutputTotalChars));
    }

    const int chars_width = static_cast<int>(chars_width_i64);
    const int chars_height = static_cast<int>(chars_height_i64);

    TargetCanvasGeometry geometry;
    geometry.chars_width = chars_width;
    geometry.chars_height = chars_height;
    geometry.cell_pixel_width = cell_pixel_width;
    geometry.pixel_width = chars_width * cell_pixel_width;
    geometry.pixel_height = chars_height * kCellPixelHeight;
    return vchar64::Result<TargetCanvasGeometry>::ok(geometry);
}

// Applies gamma, contrast, brightness, and Rec. 709 saturation in normalized [0, 1] RGB space.
[[nodiscard]] QRgb AdjustPixelRgb(
    QRgb pixel,
    double brightness_norm,
    double contrast_factor,
    double saturation_factor,
    double gamma_exponent) noexcept
{
    double red = static_cast<double>(qRed(pixel)) / 255.0;
    double green = static_cast<double>(qGreen(pixel)) / 255.0;
    double blue = static_cast<double>(qBlue(pixel)) / 255.0;

    if (std::abs(gamma_exponent - 1.0) > 1e-6) {
        red = std::pow(red, gamma_exponent);
        green = std::pow(green, gamma_exponent);
        blue = std::pow(blue, gamma_exponent);
    }

    red = ((red - 0.5) * contrast_factor) + 0.5 + brightness_norm;
    green = ((green - 0.5) * contrast_factor) + 0.5 + brightness_norm;
    blue = ((blue - 0.5) * contrast_factor) + 0.5 + brightness_norm;

    red = std::clamp(red, 0.0, 1.0);
    green = std::clamp(green, 0.0, 1.0);
    blue = std::clamp(blue, 0.0, 1.0);

    if (std::abs(saturation_factor - 1.0) > 1e-6) {
        const double luma = (0.2126 * red) + (0.7152 * green) + (0.0722 * blue);
        red = std::clamp(luma + ((red - luma) * saturation_factor), 0.0, 1.0);
        green = std::clamp(luma + ((green - luma) * saturation_factor), 0.0, 1.0);
        blue = std::clamp(luma + ((blue - luma) * saturation_factor), 0.0, 1.0);
    }

    const int output_red = std::clamp(static_cast<int>(std::lround(red * 255.0)), 0, 255);
    const int output_green = std::clamp(static_cast<int>(std::lround(green * 255.0)), 0, 255);
    const int output_blue = std::clamp(static_cast<int>(std::lround(blue * 255.0)), 0, 255);
    return qRgb(output_red, output_green, output_blue);
}

// Blends straight-alpha `ARGB32` pixels in place over `(matte_r, matte_g, matte_b)`.
void CompositeStraightAlphaInPlace(
    QImage& argb_image,
    int matte_r,
    int matte_g,
    int matte_b,
    QRgb matte_rgb) noexcept
{
    for (int row = 0; row < argb_image.height(); ++row) {
        QRgb* const line = static_cast<QRgb*>(static_cast<void*>(argb_image.scanLine(row)));
        for (int col = 0; col < argb_image.width(); ++col) {
            const QRgb pixel = line[col];
            const int alpha = qAlpha(pixel);
            if (alpha == 255) {
                line[col] = qRgb(qRed(pixel), qGreen(pixel), qBlue(pixel));
            } else if (alpha == 0) {
                line[col] = matte_rgb;
            } else {
                const int inverse_alpha = 255 - alpha;
                const int blended_r = ((qRed(pixel) * alpha) + (matte_r * inverse_alpha) + 127) / 255;
                const int blended_g = ((qGreen(pixel) * alpha) + (matte_g * inverse_alpha) + 127) / 255;
                const int blended_b = ((qBlue(pixel) * alpha) + (matte_b * inverse_alpha) + 127) / 255;
                line[col] = qRgb(blended_r, blended_g, blended_b);
            }
        }
    }
}

// Blends premultiplied-alpha `ARGB32_Premultiplied` pixels into opaque `ARGB32`
// over `(matte_r, matte_g, matte_b)` without reallocating a full-resolution buffer.
[[nodiscard]] QImage CompositePremultipliedToOpaqueArgb32(
    const QImage& premul_image,
    int matte_r,
    int matte_g,
    int matte_b,
    QRgb matte_rgb)
{
    QImage output(premul_image.size(), QImage::Format_ARGB32);
    if (output.isNull()) {
        return { };
    }
    for (int row = 0; row < premul_image.height(); ++row) {
        const QRgb* const src_line = static_cast<const QRgb*>(static_cast<const void*>(premul_image.constScanLine(row)));
        QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(output.scanLine(row)));
        for (int col = 0; col < premul_image.width(); ++col) {
            const QRgb pixel = src_line[col];
            const int alpha = qAlpha(pixel);
            if (alpha == 255) {
                dst_line[col] = qRgb(qRed(pixel), qGreen(pixel), qBlue(pixel));
            } else if (alpha == 0) {
                dst_line[col] = matte_rgb;
            } else {
                const int inverse_alpha = 255 - alpha;
                const int blended_r = std::clamp(qRed(pixel) + ((matte_r * inverse_alpha) + 127) / 255, 0, 255);
                const int blended_g = std::clamp(qGreen(pixel) + ((matte_g * inverse_alpha) + 127) / 255, 0, 255);
                const int blended_b = std::clamp(qBlue(pixel) + ((matte_b * inverse_alpha) + 127) / 255, 0, 255);
                dst_line[col] = qRgb(blended_r, blended_g, blended_b);
            }
        }
    }
    return output;
}

// Scales first (in premultiplied alpha when smooth-filtering transparent sources)
// and composites alpha over `alphaMatteColor` on the bounded target canvas so
// large transparent inputs never allocate two full-resolution ARGB32 buffers
// while still preventing hidden transparent RGB halos on smooth edges.
[[nodiscard]] vchar64::Result<QImage> PrepareAdjustedCanvas(
    const QImage& source,
    const vchar64::ImageConversionOptions& options,
    TargetCanvasGeometry& out_geometry)
{
    if (source.isNull() || source.width() <= 0 || source.height() <= 0) {
        return vchar64::Result<QImage>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Source image is null or empty"));
    }

    const vchar64::Result<TargetCanvasGeometry> geometry_result = ComputeTargetCharCanvas(source.size(), options);
    if (!geometry_result.isOk()) {
        return vchar64::Result<QImage>::err(geometry_result.error().code, geometry_result.error().detail);
    }
    out_geometry = geometry_result.value();

    const bool source_has_alpha = source.hasAlphaChannel();
    const QColor matte_color = Palette::getColor(static_cast<int>(options.alphaMatteColor & kColorNibbleMask));
    const QRgb matte_rgb = matte_color.rgba();
    const int matte_r = matte_color.red();
    const int matte_g = matte_color.green();
    const int matte_b = matte_color.blue();

    QImage canvas;
    if (options.scaleMode == vchar64::ImageScaleMode::kOriginal) {
        const QImage argb = (source.format() == QImage::Format_ARGB32)
            ? source
            : source.convertToFormat(QImage::Format_ARGB32);
        if (argb.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to normalize source image to ARGB32"));
        }

        canvas = QImage(out_geometry.pixel_width, out_geometry.pixel_height, QImage::Format_ARGB32);
        if (canvas.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to allocate target canvas buffer"));
        }
        canvas.fill(matte_rgb);
        const int copy_width = std::min(argb.width(), canvas.width());
        const int copy_height = std::min(argb.height(), canvas.height());
        for (int row = 0; row < copy_height; ++row) {
            const QRgb* const src_line = static_cast<const QRgb*>(static_cast<const void*>(argb.constScanLine(row)));
            QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(canvas.scanLine(row)));
            if (!source_has_alpha) {
                std::copy_n(src_line, static_cast<size_t>(copy_width), dst_line);
            } else {
                for (int col = 0; col < copy_width; ++col) {
                    const QRgb pixel = src_line[col];
                    const int alpha = qAlpha(pixel);
                    if (alpha == 255) {
                        dst_line[col] = qRgb(qRed(pixel), qGreen(pixel), qBlue(pixel));
                    } else if (alpha == 0) {
                        dst_line[col] = matte_rgb;
                    } else {
                        const int inverse_alpha = 255 - alpha;
                        const int blended_r = ((qRed(pixel) * alpha) + (matte_r * inverse_alpha) + 127) / 255;
                        const int blended_g = ((qGreen(pixel) * alpha) + (matte_g * inverse_alpha) + 127) / 255;
                        const int blended_b = ((qBlue(pixel) * alpha) + (matte_b * inverse_alpha) + 127) / 255;
                        dst_line[col] = qRgb(blended_r, blended_g, blended_b);
                    }
                }
            }
        }
    } else {
        const Qt::TransformationMode mode = options.smoothScaling
            ? Qt::SmoothTransformation
            : Qt::FastTransformation;
        QImage scaled = source.scaled(out_geometry.pixel_width, out_geometry.pixel_height, Qt::IgnoreAspectRatio, mode);
        if (scaled.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to scale source image to target canvas"));
        }

        if (!source_has_alpha) {
            canvas = (scaled.format() == QImage::Format_ARGB32)
                ? std::move(scaled)
                : scaled.convertToFormat(QImage::Format_ARGB32);
        } else if (scaled.format() == QImage::Format_ARGB32_Premultiplied) {
            canvas = CompositePremultipliedToOpaqueArgb32(scaled, matte_r, matte_g, matte_b, matte_rgb);
        } else {
            canvas = (scaled.format() == QImage::Format_ARGB32)
                ? std::move(scaled)
                : scaled.convertToFormat(QImage::Format_ARGB32);
            if (!canvas.isNull()) {
                CompositeStraightAlphaInPlace(canvas, matte_r, matte_g, matte_b, matte_rgb);
            }
        }
        if (canvas.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to allocate composited target canvas"));
        }
    }

    const int clamped_brightness = std::clamp(options.adjustments.brightness, -100, 100);
    const int clamped_contrast = std::clamp(options.adjustments.contrast, -100, 100);
    const int clamped_saturation = std::clamp(options.adjustments.saturation, -100, 100);
    const double clamped_gamma = std::clamp(options.adjustments.gamma, 0.20, 3.00);

    const bool has_adjustments = (clamped_brightness != 0)
        || (clamped_contrast != 0)
        || (clamped_saturation != 0)
        || (std::abs(clamped_gamma - 1.0) > 1e-6);

    if (has_adjustments) {
        const double brightness_norm = static_cast<double>(clamped_brightness) / 100.0;
        const double contrast_255 = static_cast<double>(clamped_contrast) * 2.55;
        const double contrast_factor = (259.0 * (contrast_255 + 255.0))
            / (255.0 * (259.0 - std::min(contrast_255, 258.0)));
        const double saturation_factor = 1.0 + (static_cast<double>(clamped_saturation) / 100.0);

        for (int row = 0; row < canvas.height(); ++row) {
            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(canvas.scanLine(row)));
            for (int col = 0; col < canvas.width(); ++col) {
                line[col] = AdjustPixelRgb(line[col], brightness_norm, contrast_factor, saturation_factor, clamped_gamma);
            }
        }
    }

    canvas.setDevicePixelRatio(1.0);
    return vchar64::Result<QImage>::ok(std::move(canvas));
}

// Counts C64 palette color frequencies inside `grid.crop_rect` so automatic background
// register selection ignores pixels outside the active crop region.
[[nodiscard]] std::array<int, kColorCount> BuildCropColorHistogram(
    const SampleGrid& grid,
    vchar64::ColorDistanceMetric metric)
{
    std::array<int, kColorCount> crop_histogram { };
    const int crop_end_y = grid.crop_rect.y() + grid.crop_rect.height();
    const int crop_end_x = grid.crop_rect.x() + grid.crop_rect.width();
    for (int char_y = grid.crop_rect.y(); char_y < crop_end_y; ++char_y) {
        for (int char_x = grid.crop_rect.x(); char_x < crop_end_x; ++char_x) {
            for (int local_y = 0; local_y < 8; ++local_y) {
                for (int local_x = 0; local_x < grid.cell_pixel_width; ++local_x) {
                    const uint8_t color_index = (grid.sample_indices != nullptr)
                        ? grid.ReadColorIndex(char_x, char_y, local_x, local_y)
                        : FindClosestPaletteColor(
                              grid.ReadRgb(char_x, char_y, local_x, local_y),
                              grid.palette,
                              metric,
                              grid.ReadLab(char_x, char_y, local_x, local_y));
                    crop_histogram[static_cast<size_t>(color_index & kColorNibbleMask)]++;
                }
            }
        }
    }
    return crop_histogram;
}

// Resolves the four shared VIC-II background registers ($D021..$D024) from crop
// color counts or manual overrides, returning four distinct palette indices in 0..15.
[[nodiscard]] std::array<uint8_t, 4> ResolveSharedRegisters(
    const std::array<int, kColorCount>& counts,
    const vchar64::ImageConversionOptions& options)
{
    if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
        return {
            static_cast<uint8_t>(options.manualBgColors[0] & kColorNibbleMask),
            static_cast<uint8_t>(options.manualBgColors[1] & kColorNibbleMask),
            static_cast<uint8_t>(options.manualBgColors[2] & kColorNibbleMask),
            static_cast<uint8_t>(options.manualBgColors[3] & kColorNibbleMask),
        };
    }

    std::vector<std::pair<int, int>> ranked;
    ranked.reserve(kColorCount);
    for (int color = 0; color < kColorCount; ++color) {
        ranked.emplace_back(counts[static_cast<size_t>(color)], color);
    }
    std::sort(ranked.begin(), ranked.end());
    std::reverse(ranked.begin(), ranked.end());

    std::array<uint8_t, 4> resolved { };
    std::array<bool, kColorCount> used { };
    size_t write_pos = 0U;

    const auto try_append = [&](int color_index) {
        if (write_pos >= 4U) {
            return;
        }
        const size_t slot = static_cast<size_t>(color_index);
        if (used[slot]) {
            return;
        }
        used[slot] = true;
        resolved[write_pos++] = static_cast<uint8_t>(color_index);
    };

    if (options.registerMode == vchar64::RegisterSelectionMode::kAutoMostUsedHigh) {
        for (const std::pair<int, int>& entry : ranked) {
            if (entry.first > 0 && entry.second >= 8) {
                try_append(entry.second);
            }
        }
        for (const std::pair<int, int>& entry : ranked) {
            if (entry.first > 0 && entry.second < 8) {
                try_append(entry.second);
            }
        }
        for (int color = 8; color < kColorCount; ++color) {
            try_append(color);
        }
        for (int color = 0; color < 8; ++color) {
            try_append(color);
        }
        return resolved;
    }

    for (const std::pair<int, int>& entry : ranked) {
        if (entry.first > 0) {
            try_append(entry.second);
        }
    }
    constexpr std::array<int, 4> kDefaultFallbacks = { 0, 11, 12, 15 };
    for (const int fallback : kDefaultFallbacks) {
        try_append(fallback);
    }
    for (int color = 0; color < kColorCount; ++color) {
        try_append(color);
    }
    return resolved;
}

// Returns the color from `candidates` closest to `color_index` in Koala's
// luminance order, or 0 when `candidates` is empty.
[[nodiscard]] int GetColorByLuminanceProximity(
    int color_index,
    const std::vector<int>& candidates)
{
    if (candidates.empty()) {
        return 0;
    }
    const int clamped_color = static_cast<int>(static_cast<unsigned int>(color_index) & kColorNibbleMask);
    int target_pos = 0;
    for (int order_pos = 0; order_pos < kColorCount; ++order_pos) {
        if (kLuminanceOrder[static_cast<size_t>(order_pos)] == clamped_color) {
            target_pos = order_pos;
            break;
        }
    }

    int best_color = candidates.front();
    int best_score = -1;
    for (int order_pos = 0; order_pos < kColorCount; ++order_pos) {
        const int candidate = kLuminanceOrder[static_cast<size_t>(order_pos)];
        if (std::find(candidates.begin(), candidates.end(), candidate) == candidates.end()) {
            continue;
        }
        const int score = std::max(0, kColorCount - std::abs(target_pos - order_pos));
        if (score > best_score || (score == best_score && candidate > best_color)) {
            best_score = score;
            best_color = candidate;
        }
    }
    return best_color;
}

// Returns the color from `candidates` with the highest proximity score to
// `color_index` across Koala's 5 artist palette cycles, or 0 when empty.
[[nodiscard]] int GetColorByPaletteProximity(
    int color_index,
    const std::vector<int>& candidates)
{
    if (candidates.empty()) {
        return 0;
    }
    const int clamped_color = static_cast<int>(static_cast<unsigned int>(color_index) & kColorNibbleMask);
    std::array<int, kColorCount> scores { };
    for (const PaletteCycle& cycle : kPaletteCycles) {
        int match_pos = -1;
        for (int cycle_pos = 0; cycle_pos < cycle.length; ++cycle_pos) {
            if (cycle.colors[cycle_pos] == clamped_color) {
                match_pos = cycle_pos;
                break;
            }
        }
        if (match_pos == -1) {
            continue;
        }
        for (int cycle_pos = 0; cycle_pos < cycle.length; ++cycle_pos) {
            const int candidate = cycle.colors[cycle_pos];
            if (std::find(candidates.begin(), candidates.end(), candidate) != candidates.end()) {
                scores[static_cast<size_t>(candidate)] += std::max(0, 9 - std::abs(match_pos - cycle_pos));
            }
        }
    }

    int best_color = candidates.front();
    int best_score = -1;
    for (const int candidate : candidates) {
        const int score = scores[static_cast<size_t>(static_cast<unsigned int>(candidate) & kColorNibbleMask)];
        if (score > best_score || (score == best_score && candidate > best_color)) {
            best_score = score;
            best_color = candidate;
        }
    }
    return best_color;
}

// Picks the Color RAM foreground color (0..7) for a 4x8 Koala cell. When the most
// frequent non-background color is >= 8, maps it to a low-index candidate via Koala
// proximity heuristics and records the displaced high color in `out_high_color` (-1 if none).
[[nodiscard]] int FindKoalaCellColorRam(
    const std::array<int, 32>& cell_colors,
    const std::array<uint8_t, 3>& bg_registers,
    bool prefer_low_foreground,
    vchar64::ColorDistanceMetric metric,
    int& out_high_color)
{
    out_high_color = -1;
    std::vector<std::pair<int, int>> used_colors;
    used_colors.reserve(kColorCount);
    for (int color = 0; color < kColorCount; ++color) {
        used_colors.emplace_back(0, color);
    }
    for (const int color : cell_colors) {
        used_colors[static_cast<size_t>(static_cast<unsigned int>(color) & kColorNibbleMask)].first++;
    }
    std::sort(used_colors.begin(), used_colors.end());
    std::reverse(used_colors.begin(), used_colors.end());

    const auto is_bg_register = [&](int color) {
        return color == static_cast<int>(bg_registers[0])
            || color == static_cast<int>(bg_registers[1])
            || color == static_cast<int>(bg_registers[2]);
    };

    int cached_color = -1;
    int cached_high_color = -1;
    for (const std::pair<int, int>& entry : used_colors) {
        if (entry.first <= 0 || is_bg_register(entry.second)) {
            continue;
        }
        if (entry.second < 8) {
            return entry.second;
        }
        if (!prefer_low_foreground || cached_color == -1) {
            std::vector<int> candidates;
            candidates.reserve(8U);
            for (int low = 0; low < 8; ++low) {
                if (!is_bg_register(low)) {
                    candidates.push_back(low);
                }
            }
            cached_color = (metric == vchar64::ColorDistanceMetric::kLuminance)
                ? GetColorByLuminanceProximity(entry.second, candidates)
                : GetColorByPaletteProximity(entry.second, candidates);
            cached_high_color = entry.second;
            if (!prefer_low_foreground) {
                out_high_color = cached_high_color;
                return cached_color;
            }
        }
    }

    if (cached_color != -1) {
        out_high_color = cached_high_color;
        return cached_color;
    }
    return 0;
}

// Quantizes a 4x8 Koala cell into 2bpp multicolor bytes using optional 11-mask
// neighbor error propagation followed by a legal-color proximity fallback.
void QuantizeKoalaCell(
    const std::array<int, 32>& cell_colors,
    const std::array<uint8_t, 3>& bg_registers,
    int foreground_low,
    int high_color_ram,
    vchar64::ColorDistanceMetric metric,
    const PaletteInfo& palette,
    State::CharGlyph& out_glyph)
{
    std::array<int, 32> working = cell_colors;
    const auto is_legal = [&](int color) {
        return color == foreground_low
            || color == static_cast<int>(bg_registers[0])
            || color == static_cast<int>(bg_registers[1])
            || color == static_cast<int>(bg_registers[2]);
    };

    const std::vector<int> legal_colors = {
        static_cast<int>(bg_registers[0]),
        static_cast<int>(bg_registers[1]),
        static_cast<int>(bg_registers[2]),
        foreground_low,
    };

    if (metric == vchar64::ColorDistanceMetric::kNeighbor) {
        for (const uint8_t mask : kNeighborMasks) {
            bool changed = false;
            do {
                changed = false;
                for (int local_y = 0; local_y < 8; ++local_y) {
                    for (int local_x = 0; local_x < 4; ++local_x) {
                        const size_t pos = static_cast<size_t>((local_y * 4) + local_x);
                        const int current = working[pos];
                        if (is_legal(current)) {
                            continue;
                        }
                        if (high_color_ram != -1 && current == high_color_ram) {
                            working[pos] = foreground_low;
                            changed = true;
                            continue;
                        }

                        std::array<int, kColorCount> neighbor_counts { };
                        for (size_t dir = 0U; dir < kNeighborOffsets.size(); ++dir) {
                            if ((mask & static_cast<uint8_t>(1U << dir)) == 0U) {
                                continue;
                            }
                            const int neighbor_x = local_x + kNeighborOffsets[dir][0];
                            const int neighbor_y = local_y + kNeighborOffsets[dir][1];
                            if (neighbor_x < 0 || neighbor_x >= 4 || neighbor_y < 0 || neighbor_y >= 8) {
                                continue;
                            }
                            const int neighbor_color = working[static_cast<size_t>((neighbor_y * 4) + neighbor_x)];
                            if (neighbor_color >= 0 && neighbor_color < kColorCount) {
                                neighbor_counts[static_cast<size_t>(neighbor_color)]++;
                            }
                        }
                        int best_count = 0;
                        int best_neighbor = kColorCount - 1;
                        for (int color = 0; color < kColorCount; ++color) {
                            if (neighbor_counts[static_cast<size_t>(color)] >= best_count) {
                                best_count = neighbor_counts[static_cast<size_t>(color)];
                                best_neighbor = color;
                            }
                        }
                        if (best_count > 0 && is_legal(best_neighbor)) {
                            working[pos] = best_neighbor;
                            changed = true;
                        }
                    }
                }
            } while (changed);
        }
    }

    // Final proximity fallback ensures isolated pixels in 5+ color cells never drop silently to pen 00.
    for (int& pixel_color : working) {
        if (is_legal(pixel_color)) {
            continue;
        }
        if (metric == vchar64::ColorDistanceMetric::kLuminance) {
            pixel_color = GetColorByLuminanceProximity(pixel_color, legal_colors);
        } else if (metric == vchar64::ColorDistanceMetric::kPaletteCycle) {
            pixel_color = GetColorByPaletteProximity(pixel_color, legal_colors);
        } else {
            int best_legal = legal_colors[0];
            double best_distance = std::numeric_limits<double>::max();
            for (const int candidate : legal_colors) {
                const double distance = palette.lab_distance_sq[static_cast<size_t>(pixel_color)]
                                                               [static_cast<size_t>(candidate)];
                if (distance < best_distance) {
                    best_distance = distance;
                    best_legal = candidate;
                }
            }
            pixel_color = best_legal;
        }
    }

    for (int local_y = 0; local_y < 8; ++local_y) {
        uint8_t row_byte = 0U;
        for (int local_x = 0; local_x < 4; ++local_x) {
            const int color = working[static_cast<size_t>((local_y * 4) + local_x)];
            unsigned int pen = 0U;
            if (color == static_cast<int>(bg_registers[0])) {
                pen = 0U;
            } else if (color == static_cast<int>(bg_registers[1])) {
                pen = 1U;
            } else if (color == static_cast<int>(bg_registers[2])) {
                pen = 2U;
            } else {
                pen = 3U;
            }
            const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
            row_byte = static_cast<uint8_t>(row_byte | static_cast<uint8_t>(pen << shift));
        }
        out_glyph[static_cast<size_t>(local_y)] = row_byte;
    }
}

// Computes distances from `pixel` to all 16 C64 palette entries while reusing
// `cached_pixel_lab` when non-null (otherwise converting to CIELAB at most once).
[[nodiscard]] std::array<double, kColorCount> ComputePixelPaletteDistances(
    const RgbPixel& pixel,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric,
    bool use_lab,
    const LabColor* cached_pixel_lab = nullptr) noexcept
{
    LabColor pixel_lab { };
    const LabColor* lab_ptr = cached_pixel_lab;
    if (use_lab && lab_ptr == nullptr) {
        pixel_lab = RgbToLab(pixel.r, pixel.g, pixel.b);
        lab_ptr = &pixel_lab;
    }
    std::array<double, kColorCount> row { };
    for (int color = 0; color < kColorCount; ++color) {
        row[static_cast<size_t>(color)] = ComputeColorDistance(pixel, color, palette, metric, lab_ptr);
    }
    return row;
}

// Populates `out_distances[0..pixel_count - 1]` with per-pixel palette distances for a single
// `cell_pixel_width x 8` cell (32 pixels in Multicolor geometry, 64 in Hi-Res/ECM), returning pixel_count.
[[nodiscard]] int FillCellPixelDistances(
    const SampleGrid& grid,
    int char_x,
    int char_y,
    std::array<std::array<double, kColorCount>, 64>& out_distances) noexcept
{
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
    int pixel_count = 0;
    for (int local_y = 0; local_y < 8; ++local_y) {
        for (int local_x = 0; local_x < grid.cell_pixel_width; ++local_x) {
            const RgbPixel pixel = grid.ReadRgb(char_x, char_y, local_x, local_y);
            const LabColor* const lab_ptr = grid.ReadLab(char_x, char_y, local_x, local_y);
            out_distances[static_cast<size_t>(pixel_count++)] = ComputePixelPaletteDistances(
                pixel, grid.palette, grid.rgb_metric, use_lab, lab_ptr);
        }
    }
    return pixel_count;
}

// Evaluates all 4 ECM background banks ($D021..$D024) for a single cell using precomputed
// per-pixel palette distances and returns the bank index (0..3) with lowest total error.
[[nodiscard]] EcmBankChoice SolveCellEcmBankFromDists(
    const std::array<std::array<double, kColorCount>, 64>& cell_distances,
    int pixel_count,
    const std::array<uint8_t, 4>& resolved_bg,
    int candidate_fg) noexcept
{
    const size_t fg_slot = static_cast<size_t>(static_cast<unsigned int>(candidate_fg) & kColorNibbleMask);
    EcmBankChoice best;
    best.error = std::numeric_limits<double>::max();
    for (int bank = 0; bank < 4; ++bank) {
        double bank_error = 0.0;
        const size_t bg_slot = static_cast<size_t>(resolved_bg[static_cast<size_t>(bank)] & kColorNibbleMask);
        for (int i = 0; i < pixel_count; ++i) {
            const std::array<double, kColorCount>& row = cell_distances[static_cast<size_t>(i)];
            bank_error += std::min(row[bg_slot], row[fg_slot]);
        }
        if (bank_error < best.error) {
            best.error = bank_error;
            best.bank = bank;
        }
    }
    return best;
}

// Computes total quantization error for one cell under `candidate_fg` from precomputed
// per-pixel distances (avoiding redundant CIELAB conversions across candidate colors).
[[nodiscard]] double ComputeCellErrorForFgFromDists(
    const std::array<std::array<double, kColorCount>, 64>& cell_distances,
    int pixel_count,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    int candidate_fg) noexcept
{
    if (grid.is_ecm) {
        return SolveCellEcmBankFromDists(cell_distances, pixel_count, resolved_bg, candidate_fg).error;
    }

    const size_t fg_slot = static_cast<size_t>(static_cast<unsigned int>(candidate_fg) & kColorNibbleMask);
    const size_t bg0_slot = static_cast<size_t>(resolved_bg[0] & kColorNibbleMask);
    double total_error = 0.0;
    if (grid.is_multicolor_geometry) {
        const size_t bg1_slot = static_cast<size_t>(resolved_bg[1] & kColorNibbleMask);
        const size_t bg2_slot = static_cast<size_t>(resolved_bg[2] & kColorNibbleMask);
        for (int i = 0; i < pixel_count; ++i) {
            const std::array<double, kColorCount>& row = cell_distances[static_cast<size_t>(i)];
            total_error += std::min({ row[bg0_slot], row[bg1_slot], row[bg2_slot], row[fg_slot] });
        }
        return total_error;
    }

    for (int i = 0; i < pixel_count; ++i) {
        const std::array<double, kColorCount>& row = cell_distances[static_cast<size_t>(i)];
        total_error += std::min(row[bg0_slot], row[fg_slot]);
    }
    return total_error;
}

// Precomputes per-pixel distances to all 16 C64 palette colors across `grid.crop_rect`.
[[nodiscard]] std::vector<std::array<double, kColorCount>> BuildCropPixelDistances(
    const SampleGrid& grid)
{
    const int64_t crop_pixels = static_cast<int64_t>(grid.crop_rect.width())
        * static_cast<int64_t>(grid.crop_rect.height())
        * static_cast<int64_t>(grid.cell_pixel_width) * 8LL;
    std::vector<std::array<double, kColorCount>> distances;
    distances.reserve(static_cast<size_t>(std::max<int64_t>(0LL, crop_pixels)));
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
    const int crop_end_y = grid.crop_rect.y() + grid.crop_rect.height();
    const int crop_end_x = grid.crop_rect.x() + grid.crop_rect.width();
    for (int char_y = grid.crop_rect.y(); char_y < crop_end_y; ++char_y) {
        for (int char_x = grid.crop_rect.x(); char_x < crop_end_x; ++char_x) {
            for (int local_y = 0; local_y < 8; ++local_y) {
                for (int local_x = 0; local_x < grid.cell_pixel_width; ++local_x) {
                    const RgbPixel pixel = grid.ReadRgb(char_x, char_y, local_x, local_y);
                    const LabColor* const lab_ptr = grid.ReadLab(char_x, char_y, local_x, local_y);
                    distances.push_back(ComputePixelPaletteDistances(pixel, grid.palette, grid.rgb_metric, use_lab, lab_ptr));
                }
            }
        }
    }
    return distances;
}

// Precomputes per-pixel distances to all 16 C64 palette colors for the active cells
// of a WxH tile placement (at most `State::MAX_TILE_WIDTH * State::MAX_TILE_HEIGHT * 64`
// = 32*32*64 = 65,536 pixels).
[[nodiscard]] std::vector<std::array<double, kColorCount>> BuildPlacementPixelDistances(
    const SampleGrid& grid,
    int base_char_x,
    int base_char_y)
{
    std::vector<std::array<double, kColorCount>> distances;
    distances.reserve(static_cast<size_t>(grid.tile_width * grid.tile_height * grid.cell_pixel_width * 8));
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);

    for (int sub_y = 0; sub_y < grid.tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < grid.tile_width; ++sub_x) {
            const int char_x = base_char_x + sub_x;
            const int char_y = base_char_y + sub_y;
            if (!grid.IsCellInsideCrop(char_x, char_y)) {
                continue;
            }
            for (int local_y = 0; local_y < 8; ++local_y) {
                for (int local_x = 0; local_x < grid.cell_pixel_width; ++local_x) {
                    const RgbPixel pixel = grid.ReadRgb(char_x, char_y, local_x, local_y);
                    const LabColor* const lab_ptr = grid.ReadLab(char_x, char_y, local_x, local_y);
                    distances.push_back(ComputePixelPaletteDistances(pixel, grid.palette, grid.rgb_metric, use_lab, lab_ptr));
                }
            }
        }
    }
    return distances;
}

// Evaluates all C(16, 2) = 120 canonical pairs (VmxLo < VmxHi) over a precomputed
// pixel distance matrix and returns the exact lowest-error Bitmap Hi-Res pair.
[[nodiscard]] BitmapHiResPair SolveBitmapHiResPairFromDists(
    const std::vector<std::array<double, kColorCount>>& distances) noexcept
{
    if (distances.empty()) {
        return BitmapHiResPair { 0U, 1U };
    }
    double best_error = std::numeric_limits<double>::max();
    uint8_t best_lo = 0U;
    uint8_t best_hi = 1U;
    for (int c0 = 0; c0 < kColorCount; ++c0) {
        for (int c1 = c0 + 1; c1 < kColorCount; ++c1) {
            double pair_error = 0.0;
            for (const std::array<double, kColorCount>& row : distances) {
                pair_error += std::min(row[static_cast<size_t>(c0)], row[static_cast<size_t>(c1)]);
            }
            if (pair_error < best_error) {
                best_error = pair_error;
                best_lo = static_cast<uint8_t>(c0);
                best_hi = static_cast<uint8_t>(c1);
            }
        }
    }
    return BitmapHiResPair { best_lo, best_hi };
}

// Evaluates all C(16, 2) = 120 canonical pairs (VmxLo < VmxHi) for whole-canvas GLOBAL
// Bitmap Hi-Res mode using exact pixel distances when small, or weighted histogram fallback.
[[nodiscard]] BitmapHiResPair SolveGlobalBitmapHiResPair(
    const SampleGrid& grid,
    const std::array<int, kColorCount>& crop_histogram)
{
    const int64_t crop_pixels = static_cast<int64_t>(grid.crop_rect.width())
        * static_cast<int64_t>(grid.crop_rect.height())
        * static_cast<int64_t>(grid.cell_pixel_width) * 8LL;
    if (crop_pixels <= 4096LL) {
        return SolveBitmapHiResPairFromDists(BuildCropPixelDistances(grid));
    }

    std::array<std::array<double, kColorCount>, kColorCount> color_distances { };
    for (int src_color = 0; src_color < kColorCount; ++src_color) {
        const RgbPixel& src_rgb = grid.palette.rgb[static_cast<size_t>(src_color)];
        for (int dst_color = 0; dst_color < kColorCount; ++dst_color) {
            color_distances[static_cast<size_t>(src_color)][static_cast<size_t>(dst_color)] = ComputeColorDistance(
                src_rgb, dst_color, grid.palette, grid.rgb_metric, &grid.palette.lab[static_cast<size_t>(src_color)]);
        }
    }

    double best_error = std::numeric_limits<double>::max();
    uint8_t best_lo = 0U;
    uint8_t best_hi = 1U;
    for (int c0 = 0; c0 < kColorCount; ++c0) {
        for (int c1 = c0 + 1; c1 < kColorCount; ++c1) {
            double pair_error = 0.0;
            for (int src_color = 0; src_color < kColorCount; ++src_color) {
                const int weight = crop_histogram[static_cast<size_t>(src_color)];
                if (weight <= 0) {
                    continue;
                }
                const double d0 = color_distances[static_cast<size_t>(src_color)][static_cast<size_t>(c0)];
                const double d1 = color_distances[static_cast<size_t>(src_color)][static_cast<size_t>(c1)];
                pair_error += static_cast<double>(weight) * std::min(d0, d1);
            }
            if (pair_error < best_error) {
                best_error = pair_error;
                best_lo = static_cast<uint8_t>(c0);
                best_hi = static_cast<uint8_t>(c1);
            }
        }
    }
    return BitmapHiResPair { best_lo, best_hi };
}

// Finds the best 3 additional Bitmap Multicolor colors (VmxHi, VmxLo, CmxLo) alongside
// global `$D021` via greedy top-3 initialization + 1-pass coordinate refinement, returning
// them in canonical sorted order (`VmxHi <= VmxLo <= CmxLo`) to maximize glyph deduplication.
[[nodiscard]] BitmapMulticolorTriplet SolveBitmapMulticolorTripletFromDists(
    const std::vector<std::array<double, kColorCount>>& distances,
    uint8_t bg0)
{
    const uint8_t bg_color = static_cast<uint8_t>(bg0 & kColorNibbleMask);
    const size_t bg_slot = static_cast<size_t>(bg_color);
    if (distances.empty()) {
        return BitmapMulticolorTriplet { bg_color, bg_color, bg_color };
    }
    const size_t pixel_count = distances.size();

    std::vector<double> current_min_distances(pixel_count, 0.0);
    double current_total_error = 0.0;
    for (size_t i = 0U; i < pixel_count; ++i) {
        current_min_distances[i] = distances[i][bg_slot];
        current_total_error += current_min_distances[i];
    }

    std::array<uint8_t, 3> triplet { bg_color, bg_color, bg_color };
    for (size_t slot = 0U; slot < 3U; ++slot) {
        int best_color = static_cast<int>(bg_color);
        double best_error = current_total_error;
        for (int candidate = 0; candidate < kColorCount; ++candidate) {
            double candidate_error = 0.0;
            const size_t candidate_slot = static_cast<size_t>(candidate);
            for (size_t i = 0U; i < pixel_count; ++i) {
                candidate_error += std::min(current_min_distances[i], distances[i][candidate_slot]);
            }
            if (candidate_error < (best_error - 1e-9)) {
                best_error = candidate_error;
                best_color = candidate;
            }
        }
        triplet[slot] = static_cast<uint8_t>(best_color);
        const size_t chosen_slot = static_cast<size_t>(best_color);
        current_total_error = 0.0;
        for (size_t i = 0U; i < pixel_count; ++i) {
            current_min_distances[i] = std::min(current_min_distances[i], distances[i][chosen_slot]);
            current_total_error += current_min_distances[i];
        }
    }

    // 1-pass coordinate refinement: re-optimize each color holding $D021 and the other two fixed.
    std::vector<double> base_min_distances(pixel_count, 0.0);
    for (size_t slot = 0U; slot < 3U; ++slot) {
        const size_t other_a = static_cast<size_t>(triplet[(slot + 1U) % 3U]);
        const size_t other_b = static_cast<size_t>(triplet[(slot + 2U) % 3U]);
        double base_total_error = 0.0;
        for (size_t i = 0U; i < pixel_count; ++i) {
            base_min_distances[i] = std::min({ distances[i][bg_slot], distances[i][other_a], distances[i][other_b] });
            base_total_error += base_min_distances[i];
        }
        int best_color = static_cast<int>(bg_color);
        double best_error = base_total_error;
        for (int candidate = 0; candidate < kColorCount; ++candidate) {
            double candidate_error = 0.0;
            const size_t candidate_slot = static_cast<size_t>(candidate);
            for (size_t i = 0U; i < pixel_count; ++i) {
                candidate_error += std::min(base_min_distances[i], distances[i][candidate_slot]);
            }
            if (candidate_error < (best_error - 1e-9)) {
                best_error = candidate_error;
                best_color = candidate;
            }
        }
        triplet[slot] = static_cast<uint8_t>(best_color);
    }

    std::sort(triplet.begin(), triplet.end());
    return BitmapMulticolorTriplet { triplet[0], triplet[1], triplet[2] };
}

// Solves whole-canvas GLOBAL Bitmap Multicolor triplet (VmxHi <= VmxLo <= CmxLo) alongside `$D021`.
[[nodiscard]] BitmapMulticolorTriplet SolveGlobalBitmapMulticolorTriplet(
    const SampleGrid& grid,
    const std::array<int, kColorCount>& crop_histogram,
    uint8_t bg0)
{
    const int64_t crop_pixels = static_cast<int64_t>(grid.crop_rect.width())
        * static_cast<int64_t>(grid.crop_rect.height())
        * static_cast<int64_t>(grid.cell_pixel_width) * 8LL;
    if (crop_pixels <= 4096LL) {
        return SolveBitmapMulticolorTripletFromDists(BuildCropPixelDistances(grid), bg0);
    }

    // Weighted histogram formulation for large global canvases.
    std::vector<std::array<double, kColorCount>> weighted_distances;
    weighted_distances.reserve(kColorCount);
    for (int src_color = 0; src_color < kColorCount; ++src_color) {
        const int weight = crop_histogram[static_cast<size_t>(src_color)];
        if (weight <= 0) {
            continue;
        }
        const RgbPixel& src_rgb = grid.palette.rgb[static_cast<size_t>(src_color)];
        std::array<double, kColorCount> row { };
        for (int dst_color = 0; dst_color < kColorCount; ++dst_color) {
            row[static_cast<size_t>(dst_color)] = static_cast<double>(weight)
                * ComputeColorDistance(
                    src_rgb, dst_color, grid.palette, grid.rgb_metric, &grid.palette.lab[static_cast<size_t>(src_color)]);
        }
        weighted_distances.push_back(row);
    }
    return SolveBitmapMulticolorTripletFromDists(weighted_distances, bg0);
}

// Finds the global foreground color minimizing total quantization error across all
// cropped cells, respecting VIC-II's 0..7 limit in Text Multicolor mode.
// Computes per-cell palette distances once per cell so CIELAB conversion is never
// repeated across the 8..16 candidate foregrounds or 4 ECM banks.
[[nodiscard]] uint8_t SolveGlobalForeground(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg) noexcept
{
    const int max_foreground = grid.is_text_multicolor ? 8 : kColorCount;
    const int crop_end_y = grid.crop_rect.y() + grid.crop_rect.height();
    const int crop_end_x = grid.crop_rect.x() + grid.crop_rect.width();

    std::array<double, kColorCount> total_errors { };
    std::array<std::array<double, kColorCount>, 64> cell_distances { };
    for (int char_y = grid.crop_rect.y(); char_y < crop_end_y; ++char_y) {
        for (int char_x = grid.crop_rect.x(); char_x < crop_end_x; ++char_x) {
            const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_distances);
            for (int candidate_fg = 0; candidate_fg < max_foreground; ++candidate_fg) {
                total_errors[static_cast<size_t>(candidate_fg)] += ComputeCellErrorForFgFromDists(
                    cell_distances, pixel_count, grid, resolved_bg, candidate_fg);
            }
        }
    }

    double best_error = std::numeric_limits<double>::max();
    int best_fg = grid.is_text_multicolor ? 0 : 1;
    for (int candidate_fg = 0; candidate_fg < max_foreground; ++candidate_fg) {
        const double total_error = total_errors[static_cast<size_t>(candidate_fg)];
        if (total_error < best_error) {
            best_error = total_error;
            best_fg = candidate_fg;
        }
    }
    return static_cast<uint8_t>(best_fg);
}

// Solves per-tile/per-cell foreground colors (`0..7` in Text Multicolor, `0..15` otherwise),
// Bitmap Screen RAM (`(VmxHi << 4) | VmxLo`) color pairs/triplets, and per-cell ECM bank
// bits (`0xC0`) jointly across each WxH tile placement.
void SolveTilePlacements(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const vchar64::ImageConversionOptions& options,
    uint8_t solved_global_fg,
    uint8_t solved_global_screen_color,
    bool use_koala_cell_path,
    std::vector<SolvedPlacement>& placements,
    std::vector<int>& koala_high_colors)
{
    const int tile_area = grid.tile_width * grid.tile_height;
    const int max_foreground = grid.is_text_multicolor ? 8 : kColorCount;
    const uint8_t inactive_screen_color = grid.is_bitmap_hires
        ? State::packScreenColor(grid.alpha_matte_color, grid.alpha_matte_color)
        : State::kDefaultScreenColor;

    for (int tile_y = 0; tile_y < grid.map_height; ++tile_y) {
        for (int tile_x = 0; tile_x < grid.map_width; ++tile_x) {
            const size_t placement_index = static_cast<size_t>((tile_y * grid.map_width) + tile_x);
            SolvedPlacement& placement = placements[placement_index];
            if (!placement.active) {
                placement.foreground = solved_global_fg;
                placement.screen_color = inactive_screen_color;
                continue;
            }

            const int base_char_x = grid.origin_char_x + (tile_x * grid.tile_width);
            const int base_char_y = grid.origin_char_y + (tile_y * grid.tile_height);

            if (grid.is_bitmap_hires) {
                if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                    placement.screen_color = solved_global_screen_color;
                } else {
                    const std::vector<std::array<double, kColorCount>> distances = BuildPlacementPixelDistances(
                        grid, base_char_x, base_char_y);
                    const BitmapHiResPair pair = SolveBitmapHiResPairFromDists(distances);
                    placement.screen_color = State::packScreenColor(pair.vmx_hi, pair.vmx_lo);
                }
                placement.foreground = solved_global_fg;
                continue;
            }

            if (grid.is_bitmap_multicolor) {
                if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                    placement.screen_color = solved_global_screen_color;
                    placement.foreground = solved_global_fg;
                } else {
                    const std::vector<std::array<double, kColorCount>> distances = BuildPlacementPixelDistances(
                        grid, base_char_x, base_char_y);
                    const BitmapMulticolorTriplet triplet = SolveBitmapMulticolorTripletFromDists(
                        distances, resolved_bg[0]);
                    placement.screen_color = State::packScreenColor(triplet.vmx_hi, triplet.vmx_lo);
                    placement.foreground = triplet.cmx_lo;
                }
                continue;
            }

            if (use_koala_cell_path && grid.IsCellInsideCrop(base_char_x, base_char_y)) {
                std::array<int, 32> cell_colors { };
                for (int local_y = 0; local_y < 8; ++local_y) {
                    for (int local_x = 0; local_x < 4; ++local_x) {
                        cell_colors[static_cast<size_t>((local_y * 4) + local_x)] = static_cast<int>(
                            grid.ReadColorIndex(base_char_x, base_char_y, local_x, local_y));
                    }
                }
                const std::array<uint8_t, 3> bg_registers = { resolved_bg[0], resolved_bg[1], resolved_bg[2] };
                int high_color = -1;
                const int foreground_low = FindKoalaCellColorRam(
                    cell_colors,
                    bg_registers,
                    options.preferLowForeground,
                    options.colorMetric,
                    high_color);
                placement.foreground = static_cast<uint8_t>(foreground_low & 0x07);
                koala_high_colors[placement_index] = high_color;
                continue;
            }

            if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                placement.foreground = solved_global_fg;
                if (grid.is_ecm) {
                    std::array<std::array<double, kColorCount>, 64> cell_distances { };
                    for (int sub_y = 0; sub_y < grid.tile_height; ++sub_y) {
                        for (int sub_x = 0; sub_x < grid.tile_width; ++sub_x) {
                            const int char_x = base_char_x + sub_x;
                            const int char_y = base_char_y + sub_y;
                            if (!grid.IsCellInsideCrop(char_x, char_y)) {
                                continue;
                            }
                            const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_distances);
                            const EcmBankChoice choice = SolveCellEcmBankFromDists(
                                cell_distances, pixel_count, resolved_bg, placement.foreground);
                            placement.sub_banks[static_cast<size_t>((sub_y * grid.tile_width) + sub_x)] = static_cast<uint8_t>(static_cast<unsigned int>(choice.bank) << 6U);
                        }
                    }
                }
                continue;
            }

            std::array<double, kColorCount> tile_errors { };
            std::array<std::vector<uint8_t>, kColorCount> candidate_banks;
            if (grid.is_ecm) {
                for (int candidate_fg = 0; candidate_fg < max_foreground; ++candidate_fg) {
                    candidate_banks[static_cast<size_t>(candidate_fg)].assign(static_cast<size_t>(tile_area), 0U);
                }
            }

            std::array<std::array<double, kColorCount>, 64> cell_distances { };
            for (int sub_y = 0; sub_y < grid.tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < grid.tile_width; ++sub_x) {
                    const int char_x = base_char_x + sub_x;
                    const int char_y = base_char_y + sub_y;
                    if (!grid.IsCellInsideCrop(char_x, char_y)) {
                        continue;
                    }
                    const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_distances);
                    const size_t sub_index = static_cast<size_t>((sub_y * grid.tile_width) + sub_x);
                    for (int candidate_fg = 0; candidate_fg < max_foreground; ++candidate_fg) {
                        const size_t fg_slot = static_cast<size_t>(candidate_fg);
                        if (grid.is_ecm) {
                            const EcmBankChoice choice = SolveCellEcmBankFromDists(
                                cell_distances, pixel_count, resolved_bg, candidate_fg);
                            tile_errors[fg_slot] += choice.error;
                            candidate_banks[fg_slot][sub_index] = static_cast<uint8_t>(static_cast<unsigned int>(choice.bank) << 6U);
                        } else {
                            tile_errors[fg_slot] += ComputeCellErrorForFgFromDists(
                                cell_distances, pixel_count, grid, resolved_bg, candidate_fg);
                        }
                    }
                }
            }

            int best_fg = 0;
            double best_tile_error = std::numeric_limits<double>::max();
            for (int candidate_fg = 0; candidate_fg < max_foreground; ++candidate_fg) {
                const double tile_error = tile_errors[static_cast<size_t>(candidate_fg)];
                if (tile_error < best_tile_error) {
                    best_tile_error = tile_error;
                    best_fg = candidate_fg;
                }
            }

            placement.foreground = static_cast<uint8_t>(best_fg);
            if (grid.is_ecm) {
                placement.sub_banks = std::move(candidate_banks[static_cast<size_t>(best_fg)]);
            }
        }
    }
}

// Matches `target_pixel` against the legal VIC-II colors for `placement` / `sub_index`,
// ORs its encoded 1bpp or 2bpp pen bits into `out_row_byte` at `local_x`, and returns
// the selected C64 palette index (0..15). Reuses `cached_pixel_lab` when non-null.
[[nodiscard]] uint8_t QuantizeSinglePixel(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const SolvedPlacement& placement,
    size_t sub_index,
    int local_x,
    const RgbPixel& target_pixel,
    const LabColor* cached_pixel_lab,
    uint8_t& out_row_byte) noexcept
{
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
    LabColor target_lab { };
    const LabColor* target_lab_ptr = cached_pixel_lab;
    if (use_lab && target_lab_ptr == nullptr) {
        target_lab = RgbToLab(target_pixel.r, target_pixel.g, target_pixel.b);
        target_lab_ptr = &target_lab;
    }

    if (grid.is_multicolor_geometry) {
        const uint8_t vmx_hi = static_cast<uint8_t>(
            (static_cast<unsigned int>(placement.screen_color) >> 4U) & kColorNibbleMask);
        const uint8_t vmx_lo = static_cast<uint8_t>(placement.screen_color & kColorNibbleMask);
        const std::array<uint8_t, 4> legal = grid.is_bitmap_multicolor
            ? std::array<uint8_t, 4> {
                  resolved_bg[0],
                  vmx_hi,
                  vmx_lo,
                  static_cast<uint8_t>(placement.foreground & kColorNibbleMask),
              }
            : std::array<uint8_t, 4> {
                  resolved_bg[0],
                  resolved_bg[1],
                  resolved_bg[2],
                  static_cast<uint8_t>(placement.foreground & kMulticolorColorMask),
              };
        unsigned int best_pen = 0U;
        double best_distance = std::numeric_limits<double>::max();
        for (unsigned int pen = 0U; pen < 4U; ++pen) {
            const double distance = ComputeColorDistance(
                target_pixel, legal[pen], grid.palette, grid.rgb_metric, target_lab_ptr);
            if (distance < best_distance) {
                best_distance = distance;
                best_pen = pen;
            }
        }
        const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
        out_row_byte = static_cast<uint8_t>(out_row_byte | static_cast<uint8_t>(best_pen << shift));
        return legal[best_pen];
    }

    uint8_t bg_color = 0U;
    uint8_t fg_color = 1U;
    if (grid.is_bitmap_hires) {
        bg_color = static_cast<uint8_t>(placement.screen_color & kColorNibbleMask);
        fg_color = static_cast<uint8_t>(
            (static_cast<unsigned int>(placement.screen_color) >> 4U) & kColorNibbleMask);
    } else {
        const int bank = grid.is_ecm
            ? static_cast<int>((static_cast<unsigned int>(placement.sub_banks[sub_index]) >> 6U) & 0x03U)
            : 0;
        bg_color = resolved_bg[static_cast<size_t>(bank)];
        fg_color = placement.foreground;
    }
    const double bg_distance = ComputeColorDistance(
        target_pixel, bg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
    const double fg_distance = ComputeColorDistance(
        target_pixel, fg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
    if (fg_distance < bg_distance) {
        const unsigned int shift = static_cast<unsigned int>(7 - local_x);
        out_row_byte = static_cast<uint8_t>(out_row_byte | static_cast<uint8_t>(1U << shift));
        return fg_color;
    }
    return bg_color;
}

// Runs cell-aware Floyd-Steinberg dithering across the quantized map grid.
// Steps over 4x8 fat pixels in Multicolor/Bitmap Multicolor or 8x8 pixels in
// Hi-Res/ECM/Bitmap Hi-Res and clamps diffused error to `64.0 * dither_strength`.
void QuantizePlacementsFloydSteinberg(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    double dither_strength,
    std::vector<SolvedPlacement>& placements)
{
    const int work_width = grid.map_width * grid.tile_width * grid.cell_pixel_width;
    const int work_height = grid.map_height * grid.tile_height * 8;
    std::vector<FloatRgb> error_buffer(static_cast<size_t>(work_width * work_height));
    const double max_error_magnitude = 64.0 * dither_strength;

    for (int pixel_y = 0; pixel_y < work_height; ++pixel_y) {
        const int char_row = pixel_y / 8;
        const int local_y = pixel_y % 8;
        const int tile_y = char_row / grid.tile_height;
        const int sub_y = char_row % grid.tile_height;

        for (int pixel_x = 0; pixel_x < work_width; ++pixel_x) {
            const int char_col = pixel_x / grid.cell_pixel_width;
            const int local_x = pixel_x % grid.cell_pixel_width;
            const int tile_x = char_col / grid.tile_width;
            const int sub_x = char_col % grid.tile_width;

            const size_t placement_index = static_cast<size_t>((tile_y * grid.map_width) + tile_x);
            SolvedPlacement& placement = placements[placement_index];
            const int char_x = grid.origin_char_x + char_col;
            const int char_y = grid.origin_char_y + char_row;
            if (!placement.active || !grid.IsCellInsideCrop(char_x, char_y)) {
                continue;
            }

            const size_t sub_index = static_cast<size_t>((sub_y * grid.tile_width) + sub_x);
            const RgbPixel base_pixel = grid.ReadRgb(char_x, char_y, local_x, local_y);
            const FloatRgb& accumulated_error = error_buffer[static_cast<size_t>((pixel_y * work_width) + pixel_x)];

            const int adjusted_r = std::clamp(
                static_cast<int>(std::lround(
                    static_cast<double>(base_pixel.r)
                    + std::clamp(accumulated_error.r, -max_error_magnitude, max_error_magnitude))),
                0,
                255);
            const int adjusted_g = std::clamp(
                static_cast<int>(std::lround(
                    static_cast<double>(base_pixel.g)
                    + std::clamp(accumulated_error.g, -max_error_magnitude, max_error_magnitude))),
                0,
                255);
            const int adjusted_b = std::clamp(
                static_cast<int>(std::lround(
                    static_cast<double>(base_pixel.b)
                    + std::clamp(accumulated_error.b, -max_error_magnitude, max_error_magnitude))),
                0,
                255);
            const RgbPixel target_pixel {
                static_cast<uint8_t>(adjusted_r),
                static_cast<uint8_t>(adjusted_g),
                static_cast<uint8_t>(adjusted_b),
            };

            const LabColor* const target_lab_ptr = (target_pixel.r == base_pixel.r
                                                       && target_pixel.g == base_pixel.g
                                                       && target_pixel.b == base_pixel.b)
                ? grid.ReadLab(char_x, char_y, local_x, local_y)
                : nullptr;
            const uint8_t chosen_color = QuantizeSinglePixel(
                grid,
                resolved_bg,
                placement,
                sub_index,
                local_x,
                target_pixel,
                target_lab_ptr,
                placement.sub_glyphs[sub_index][static_cast<size_t>(local_y)]);

            const RgbPixel& chosen_rgb = grid.palette.rgb[static_cast<size_t>(chosen_color)];
            const double error_r = std::clamp(
                (static_cast<double>(adjusted_r) - static_cast<double>(chosen_rgb.r)) * dither_strength,
                -max_error_magnitude,
                max_error_magnitude);
            const double error_g = std::clamp(
                (static_cast<double>(adjusted_g) - static_cast<double>(chosen_rgb.g)) * dither_strength,
                -max_error_magnitude,
                max_error_magnitude);
            const double error_b = std::clamp(
                (static_cast<double>(adjusted_b) - static_cast<double>(chosen_rgb.b)) * dither_strength,
                -max_error_magnitude,
                max_error_magnitude);

            const auto diffuse = [&](int neighbor_x, int neighbor_y, double weight) {
                if (neighbor_x < 0 || neighbor_x >= work_width || neighbor_y < 0 || neighbor_y >= work_height) {
                    return;
                }
                FloatRgb& target_error = error_buffer[static_cast<size_t>((neighbor_y * work_width) + neighbor_x)];
                target_error.r = std::clamp(target_error.r + (error_r * weight), -max_error_magnitude, max_error_magnitude);
                target_error.g = std::clamp(target_error.g + (error_g * weight), -max_error_magnitude, max_error_magnitude);
                target_error.b = std::clamp(target_error.b + (error_b * weight), -max_error_magnitude, max_error_magnitude);
            };

            diffuse(pixel_x + 1, pixel_y, 7.0 / 16.0);
            diffuse(pixel_x - 1, pixel_y + 1, 3.0 / 16.0);
            diffuse(pixel_x, pixel_y + 1, 5.0 / 16.0);
            diffuse(pixel_x + 1, pixel_y + 1, 1.0 / 16.0);
        }
    }
}

// Quantizes each active tile placement into 8-byte glyph patterns using Koala
// cell heuristics, Floyd-Steinberg diffusion, or Bayer ordered dithering.
void QuantizePlacementsToGlyphs(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const vchar64::ImageConversionOptions& options,
    bool use_koala_cell_path,
    const std::vector<int>& koala_high_colors,
    std::vector<SolvedPlacement>& placements)
{
    const double dither_strength = static_cast<double>(std::clamp(options.ditherStrength, 0, 100)) / 100.0;
    const bool is_dither_disabled = (options.ditherMode == vchar64::ImageDitherMode::kNone) || (dither_strength <= 0.0);

    if (use_koala_cell_path && is_dither_disabled) {
        const std::array<uint8_t, 3> bg_registers = { resolved_bg[0], resolved_bg[1], resolved_bg[2] };
        for (int tile_y = 0; tile_y < grid.map_height; ++tile_y) {
            for (int tile_x = 0; tile_x < grid.map_width; ++tile_x) {
                const size_t placement_index = static_cast<size_t>((tile_y * grid.map_width) + tile_x);
                SolvedPlacement& placement = placements[placement_index];
                if (!placement.active) {
                    continue;
                }
                const int char_x = grid.origin_char_x + tile_x;
                const int char_y = grid.origin_char_y + tile_y;
                if (!grid.IsCellInsideCrop(char_x, char_y)) {
                    continue;
                }
                std::array<int, 32> cell_colors { };
                for (int local_y = 0; local_y < 8; ++local_y) {
                    for (int local_x = 0; local_x < 4; ++local_x) {
                        cell_colors[static_cast<size_t>((local_y * 4) + local_x)] = static_cast<int>(
                            grid.ReadColorIndex(char_x, char_y, local_x, local_y));
                    }
                }
                QuantizeKoalaCell(
                    cell_colors,
                    bg_registers,
                    static_cast<int>(placement.foreground),
                    koala_high_colors[placement_index],
                    options.colorMetric,
                    grid.palette,
                    placement.sub_glyphs[0]);
            }
        }
        return;
    }

    if (!is_dither_disabled && options.ditherMode == vchar64::ImageDitherMode::kFloydSteinberg) {
        QuantizePlacementsFloydSteinberg(grid, resolved_bg, dither_strength, placements);
        return;
    }

    const bool use_bayer = !is_dither_disabled
        && (options.ditherMode == vchar64::ImageDitherMode::kBayer2x2
            || options.ditherMode == vchar64::ImageDitherMode::kBayer4x4);

    for (int tile_y = 0; tile_y < grid.map_height; ++tile_y) {
        for (int tile_x = 0; tile_x < grid.map_width; ++tile_x) {
            const size_t placement_index = static_cast<size_t>((tile_y * grid.map_width) + tile_x);
            SolvedPlacement& placement = placements[placement_index];
            if (!placement.active) {
                continue;
            }
            const int base_char_x = grid.origin_char_x + (tile_x * grid.tile_width);
            const int base_char_y = grid.origin_char_y + (tile_y * grid.tile_height);

            for (int sub_y = 0; sub_y < grid.tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < grid.tile_width; ++sub_x) {
                    const int char_x = base_char_x + sub_x;
                    const int char_y = base_char_y + sub_y;
                    if (!grid.IsCellInsideCrop(char_x, char_y)) {
                        continue;
                    }
                    const size_t sub_index = static_cast<size_t>((sub_y * grid.tile_width) + sub_x);

                    for (int local_y = 0; local_y < 8; ++local_y) {
                        uint8_t row_byte = 0U;
                        for (int local_x = 0; local_x < grid.cell_pixel_width; ++local_x) {
                            const RgbPixel base_pixel = grid.ReadRgb(char_x, char_y, local_x, local_y);
                            RgbPixel target_pixel = base_pixel;
                            if (use_bayer) {
                                double norm_threshold = 0.0;
                                if (options.ditherMode == vchar64::ImageDitherMode::kBayer2x2) {
                                    const int matrix_value = kBayer2x2[static_cast<size_t>(local_y & 1)][static_cast<size_t>(local_x & 1)];
                                    norm_threshold = ((static_cast<double>(matrix_value) + 0.5) / 4.0) - 0.5;
                                } else {
                                    const int matrix_value = kBayer4x4[static_cast<size_t>(local_y & 3)][static_cast<size_t>(local_x & 3)];
                                    norm_threshold = ((static_cast<double>(matrix_value) + 0.5) / 16.0) - 0.5;
                                }
                                const double delta = norm_threshold * 64.0 * dither_strength;
                                target_pixel.r = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_pixel.r) + delta)), 0, 255));
                                target_pixel.g = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_pixel.g) + delta)), 0, 255));
                                target_pixel.b = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_pixel.b) + delta)), 0, 255));
                            }

                            const LabColor* const target_lab_ptr = (target_pixel.r == base_pixel.r
                                                                       && target_pixel.g == base_pixel.g
                                                                       && target_pixel.b == base_pixel.b)
                                ? grid.ReadLab(char_x, char_y, local_x, local_y)
                                : nullptr;
                            static_cast<void>(QuantizeSinglePixel(
                                grid,
                                resolved_bg,
                                placement,
                                sub_index,
                                local_x,
                                target_pixel,
                                target_lab_ptr,
                                row_byte));
                        }
                        placement.sub_glyphs[sub_index][static_cast<size_t>(local_y)] = row_byte;
                    }
                }
            }
        }
    }
}

// Computes symmetric perceptual merge error between two glyphs: Hamming bit distance
// in Text Hi-Res/ECM, contrast-weighted Hamming in Bitmap Hi-Res, or CIELAB Delta-E^2
// over 2bpp pixel pairs in Text/Bitmap Multicolor using each glyph's representative colors.
[[nodiscard]] double ComputeGlyphPairError(
    const UniqueGlyphEntry& lhs,
    const UniqueGlyphEntry& rhs,
    uint64_t lhs_bits,
    uint64_t rhs_bits,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const PaletteInfo& palette,
    double cutoff) noexcept
{
    if (grid.is_bitmap_hires) {
        const uint8_t lhs_lo = static_cast<uint8_t>(lhs.representative_screen_color & kColorNibbleMask);
        const uint8_t lhs_hi = static_cast<uint8_t>(
            (static_cast<unsigned int>(lhs.representative_screen_color) >> 4U) & kColorNibbleMask);
        const uint8_t rhs_lo = static_cast<uint8_t>(rhs.representative_screen_color & kColorNibbleMask);
        const uint8_t rhs_hi = static_cast<uint8_t>(
            (static_cast<unsigned int>(rhs.representative_screen_color) >> 4U) & kColorNibbleMask);
        const double bit_weight = 0.5
                * (palette.lab_distance_sq[static_cast<size_t>(lhs_lo)][static_cast<size_t>(lhs_hi)]
                    + palette.lab_distance_sq[static_cast<size_t>(rhs_lo)][static_cast<size_t>(rhs_hi)])
            + 1.0;
        return static_cast<double>(std::popcount(lhs_bits ^ rhs_bits)) * bit_weight;
    }

    if (!grid.is_multicolor_geometry) {
        return static_cast<double>(std::popcount(lhs_bits ^ rhs_bits));
    }

    if (lhs_bits == rhs_bits) {
        return 0.0;
    }

    const std::array<uint8_t, 4> lhs_colors = grid.is_bitmap_multicolor
        ? std::array<uint8_t, 4> {
              resolved_bg[0],
              static_cast<uint8_t>((static_cast<unsigned int>(lhs.representative_screen_color) >> 4U) & kColorNibbleMask),
              static_cast<uint8_t>(lhs.representative_screen_color & kColorNibbleMask),
              static_cast<uint8_t>(lhs.representative_fg & kColorNibbleMask),
          }
        : std::array<uint8_t, 4> {
              resolved_bg[0],
              resolved_bg[1],
              resolved_bg[2],
              lhs.representative_fg,
          };
    const std::array<uint8_t, 4> rhs_colors = grid.is_bitmap_multicolor
        ? std::array<uint8_t, 4> {
              resolved_bg[0],
              static_cast<uint8_t>((static_cast<unsigned int>(rhs.representative_screen_color) >> 4U) & kColorNibbleMask),
              static_cast<uint8_t>(rhs.representative_screen_color & kColorNibbleMask),
              static_cast<uint8_t>(rhs.representative_fg & kColorNibbleMask),
          }
        : std::array<uint8_t, 4> {
              resolved_bg[0],
              resolved_bg[1],
              resolved_bg[2],
              rhs.representative_fg,
          };

    double total_error = 0.0;
    for (size_t row = 0U; row < 8U; ++row) {
        const uint8_t lhs_byte = lhs.glyph[row];
        const uint8_t rhs_byte = rhs.glyph[row];
        if (lhs_byte == rhs_byte) {
            continue;
        }
        for (unsigned int pair = 0U; pair < 4U; ++pair) {
            const unsigned int shift = 6U - (pair * 2U);
            const size_t lhs_pen = static_cast<size_t>((static_cast<unsigned int>(lhs_byte) >> shift) & 0x03U);
            const size_t rhs_pen = static_cast<size_t>((static_cast<unsigned int>(rhs_byte) >> shift) & 0x03U);
            if (lhs_pen == rhs_pen) {
                continue;
            }
            // Evaluate symmetric cross-palette substitution error for both Text and
            // Bitmap Multicolor so contrasting pens never collapse to zero cost.
            const double lhs_error = palette.lab_distance_sq[static_cast<size_t>(lhs_colors[lhs_pen])]
                                                            [static_cast<size_t>(lhs_colors[rhs_pen])];
            const double rhs_error = palette.lab_distance_sq[static_cast<size_t>(rhs_colors[rhs_pen])]
                                                            [static_cast<size_t>(rhs_colors[lhs_pen])];
            total_error += (0.5 * (lhs_error + rhs_error)) + 1.0;
            if (total_error >= cutoff) {
                return total_error;
            }
        }
    }
    return total_error;
}

// Merges `entries` down to at most `target_count` surviving glyphs via weighted
// perceptual distance. Returns the old-to-new glyph index remap and populates
// `out_survivors` with the original indices of surviving entries.
[[nodiscard]] std::vector<int> MergeGlyphsToBudget(
    const std::vector<UniqueGlyphEntry>& entries,
    int target_count,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const PaletteInfo& palette,
    std::vector<int>& out_survivors)
{
    std::vector<int> weights(entries.size(), 0);
    std::vector<uint64_t> packed_bits(entries.size(), 0ULL);
    for (size_t entry_index = 0U; entry_index < entries.size(); ++entry_index) {
        weights[entry_index] = entries[entry_index].weight;
        std::memcpy(&packed_bits[entry_index], entries[entry_index].glyph.data(), sizeof(uint64_t));
    }

    const auto pair_error = [&](int lhs, int rhs, double cutoff) -> double {
        const size_t lhs_slot = static_cast<size_t>(lhs);
        const size_t rhs_slot = static_cast<size_t>(rhs);
        return ComputeGlyphPairError(
            entries[lhs_slot],
            entries[rhs_slot],
            packed_bits[lhs_slot],
            packed_bits[rhs_slot],
            grid,
            resolved_bg,
            palette,
            cutoff);
    };

    if (grid.is_multicolor_geometry) {
        return vchar64::mergeItemsToBudget(
            weights,
            kPreClusterCharThreshold,
            target_count,
            pair_error,
            out_survivors,
            [&](int lhs, int rhs) -> double {
                return vchar64::ComputeTwoBppLowerBound(
                    packed_bits[static_cast<size_t>(lhs)],
                    packed_bits[static_cast<size_t>(rhs)]);
            });
    }

    return vchar64::mergeItemsToBudget(
        weights,
        kPreClusterCharThreshold,
        target_count,
        pair_error,
        out_survivors);
}

// Rasterizes `tile`'s character cells into `dst_pixels` (flat C64 color indices 0..15)
// and accumulates its 16-bin color histogram in `out_histogram` for perceptual tile merging.
void RenderTilePixelsInto(
    const UniqueTileEntry& tile,
    int tile_area,
    const State::CharsetBuffer& charset,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    bool color_agnostic,
    uint8_t* dst_pixels,
    std::array<int, kColorCount>& out_histogram)
{
    static constexpr std::array<uint8_t, 4> kCanonicalMcPalette = { 0U, 2U, 5U, 1U };
    static constexpr std::array<uint8_t, 4> kCanonicalEcmBgPalette = { 0U, 2U, 5U, 6U };

    const size_t pixels_per_cell = grid.is_multicolor_geometry ? 32U : 64U;
    out_histogram.fill(0);
    const uint8_t fg_color = grid.is_text_multicolor
        ? static_cast<uint8_t>(tile.visual_foreground & kMulticolorColorMask)
        : static_cast<uint8_t>(tile.visual_foreground & kColorNibbleMask);
    const uint8_t vmx_hi = static_cast<uint8_t>(
        (static_cast<unsigned int>(tile.visual_screen_color) >> 4U) & kColorNibbleMask);
    const uint8_t vmx_lo = static_cast<uint8_t>(tile.visual_screen_color & kColorNibbleMask);

    for (int sub = 0; sub < tile_area; ++sub) {
        const uint16_t raw_char = tile.row_chars[static_cast<size_t>(sub)];
        const int bank = grid.is_ecm ? static_cast<int>((static_cast<unsigned int>(raw_char) >> 6U) & 0x03U) : 0;
        const int physical_char = grid.is_ecm ? static_cast<int>(raw_char & kEcmPhysicalMask) : static_cast<int>(raw_char);
        const uint8_t bg_color = color_agnostic
            ? (grid.is_ecm ? kCanonicalEcmBgPalette[static_cast<size_t>(bank)] : uint8_t { 0U })
            : (grid.is_bitmap_hires ? vmx_lo : resolved_bg[static_cast<size_t>(bank)]);
        const uint8_t hires_fg_color = color_agnostic
            ? uint8_t { 1U }
            : (grid.is_bitmap_hires ? vmx_hi : fg_color);
        const size_t glyph_base = static_cast<size_t>(physical_char) * 8U;
        if (glyph_base + 8U > charset.size()) {
            out_histogram[0] += static_cast<int>(pixels_per_cell);
            continue;
        }
        const size_t dst_cell_base = static_cast<size_t>(sub) * pixels_per_cell;

        for (size_t row = 0U; row < 8U; ++row) {
            const uint8_t row_byte = charset[glyph_base + row];
            if (grid.is_multicolor_geometry) {
                const std::array<uint8_t, 4> mc_colors = color_agnostic
                    ? kCanonicalMcPalette
                    : (grid.is_bitmap_multicolor
                              ? std::array<uint8_t, 4> { resolved_bg[0], vmx_hi, vmx_lo, fg_color }
                              : std::array<uint8_t, 4> { resolved_bg[0], resolved_bg[1], resolved_bg[2], fg_color });
                for (unsigned int pair = 0U; pair < 4U; ++pair) {
                    const unsigned int shift = 6U - (pair * 2U);
                    const unsigned int pen = (static_cast<unsigned int>(row_byte) >> shift) & 0x03U;
                    const uint8_t color = mc_colors[pen];
                    dst_pixels[dst_cell_base + (row * 4U) + pair] = color;
                    ++out_histogram[static_cast<size_t>(color)];
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    const bool is_fg = ((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U;
                    const uint8_t color = is_fg ? hires_fg_color : bg_color;
                    dst_pixels[dst_cell_base + (row * 8U) + bit] = color;
                    ++out_histogram[static_cast<size_t>(color)];
                }
            }
        }
    }
}

// Returns the summed squared CIELAB distance between two rendered tile pixel
// arrays, terminating early once `cutoff` is reached.
[[nodiscard]] double ComputeRenderedTileError(
    const uint8_t* lhs_pixels,
    const uint8_t* rhs_pixels,
    size_t pixel_count,
    const PaletteInfo& palette,
    double cutoff) noexcept
{
    double total_error = 0.0;
    for (size_t pixel_index = 0U; pixel_index < pixel_count; ++pixel_index) {
        const uint8_t lhs_color = lhs_pixels[pixel_index];
        const uint8_t rhs_color = rhs_pixels[pixel_index];
        if (lhs_color != rhs_color) {
            total_error += palette.lab_distance_sq[static_cast<size_t>(lhs_color)][static_cast<size_t>(rhs_color)];
            if (total_error >= cutoff) {
                return total_error;
            }
        }
    }
    return total_error;
}

// Merges `tiles` down to at most `max_allowed_tiles` surviving tiles using
// rendered pixel distance over a single contiguous pixel buffer and an
// admissible 16-bin histogram L1 lower bound. Returns the old-to-new tile index
// remap and populates `out_survivors` with the original indices of surviving tiles.
[[nodiscard]] std::vector<int> MergeTilesToBudget(
    const std::vector<UniqueTileEntry>& tiles,
    int tile_area,
    int max_allowed_tiles,
    const State::CharsetBuffer& charset,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    bool color_agnostic,
    const PaletteInfo& palette,
    std::vector<int>& out_survivors)
{
    const size_t pixels_per_cell = grid.is_multicolor_geometry ? 32U : 64U;
    const size_t tile_pixel_count = static_cast<size_t>(tile_area) * pixels_per_cell;
    std::vector<uint8_t> rendered_buffer(tiles.size() * tile_pixel_count, 0U);
    std::vector<std::array<int, kColorCount>> histograms(tiles.size());
    std::vector<int> weights(tiles.size(), 0);
    for (size_t tile_index = 0U; tile_index < tiles.size(); ++tile_index) {
        RenderTilePixelsInto(
            tiles[tile_index],
            tile_area,
            charset,
            grid,
            resolved_bg,
            color_agnostic,
            rendered_buffer.data() + (tile_index * tile_pixel_count),
            histograms[tile_index]);
        weights[tile_index] = tiles[tile_index].weight;
    }

    // For every mismatched pixel (a != b), d^2(a, b) >= 0.5 * (min_dist[a] + min_dist[b]).
    // Grouping by color gives E(A, B) >= 0.5 * sum_c(min_dist[c] * |hist_A[c] - hist_B[c]|).
    // Scaling by slightly below 0.5 absorbs IEEE-754 summation rounding so the bound
    // stays strictly admissible.
    std::array<double, kColorCount> half_min_color_dist { };
    for (int color = 0; color < kColorCount; ++color) {
        double min_dist = std::numeric_limits<double>::max();
        for (int other = 0; other < kColorCount; ++other) {
            if (other == color) {
                continue;
            }
            min_dist = std::min(min_dist, palette.lab_distance_sq[static_cast<size_t>(color)][static_cast<size_t>(other)]);
        }
        half_min_color_dist[static_cast<size_t>(color)] = min_dist * (0.5 * (1.0 - 1e-9));
    }

    return vchar64::mergeItemsToBudget(
        weights,
        kPreClusterTileThreshold,
        max_allowed_tiles,
        [&](int lhs, int rhs, double cutoff) -> double {
            return ComputeRenderedTileError(
                rendered_buffer.data() + (static_cast<size_t>(lhs) * tile_pixel_count),
                rendered_buffer.data() + (static_cast<size_t>(rhs) * tile_pixel_count),
                tile_pixel_count,
                palette,
                cutoff);
        },
        out_survivors,
        [&](int lhs, int rhs) -> double {
            const std::array<int, kColorCount>& hist_lhs = histograms[static_cast<size_t>(lhs)];
            const std::array<int, kColorCount>& hist_rhs = histograms[static_cast<size_t>(rhs)];
            double lower_bound = 0.0;
            for (size_t color = 0U; color < static_cast<size_t>(kColorCount); ++color) {
                const int diff = std::abs(hist_lhs[color] - hist_rhs[color]);
                if (diff != 0) {
                    lower_bound += static_cast<double>(diff) * half_min_color_dist[color];
                }
            }
            return lower_bound;
        });
}

// Pass 3: Deduplicates solved cell glyphs (or assigns sequential slots), clamps or
// lossily merges down to `char_limit` (64 in ECM, 4,096 in Bitmap, 256 otherwise),
// and updates each placement's `sub_physical_chars` indices. Returns the assembled charset buffer.
[[nodiscard]] State::CharsetBuffer BuildCharsetFromPlacements(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const vchar64::ImageConversionOptions& options,
    std::vector<SolvedPlacement>& placements,
    vchar64::ImageConversionStats& stats)
{
    const int tile_area = grid.tile_width * grid.tile_height;
    const int total_placements = grid.map_width * grid.map_height;
    const int max_legal_chars = grid.is_ecm
        ? State::ECM_CHAR_COUNT
        : (grid.is_bitmap ? State::kMaxBitmapChars : 256);
    const int char_limit = std::clamp(options.maxChars, 1, max_legal_chars);
    stats.charLimit = char_limit;

    int inactive_placements = 0;
    for (const SolvedPlacement& placement : placements) {
        if (!placement.active) {
            ++inactive_placements;
        }
    }
    const bool has_inactive_placements = inactive_placements > 0;

    if (!options.deduplicateChars) {
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(grid.is_bitmap ? char_limit : 256);
        int next_slot = has_inactive_placements ? 1 : 0;
        for (SolvedPlacement& placement : placements) {
            if (!placement.active) {
                continue;
            }
            for (int sub = 0; sub < tile_area; ++sub) {
                const int slot = next_slot++;
                if (slot < char_limit) {
                    std::copy_n(
                        placement.sub_glyphs[static_cast<size_t>(sub)].data(),
                        8U,
                        charset.data() + (static_cast<size_t>(slot) * 8U));
                    placement.sub_physical_chars[static_cast<size_t>(sub)] = static_cast<uint16_t>(slot);
                } else {
                    stats.exceededCharLimit = true;
                    placement.sub_physical_chars[static_cast<size_t>(sub)] = static_cast<uint16_t>(char_limit - 1);
                }
            }
        }
        stats.uniqueCharsBeforeMerge = std::max(1, next_slot);
        stats.finalCharCount = std::clamp(next_slot, 1, char_limit);
        if (grid.is_bitmap) {
            charset.resize(static_cast<size_t>(stats.finalCharCount) * 8U, uint8_t { 0U });
        }
        return charset;
    }

    std::vector<UniqueGlyphEntry> unique_glyphs;
    std::unordered_map<uint64_t, int> glyph_to_id;
    glyph_to_id.reserve(grid.is_bitmap ? 1024U : 512U);

    if (has_inactive_placements) {
        // Reserve slot 0 as an all-zero blank glyph so inactive full-canvas placements never
        // alias onto the first cropped active cell's pattern.
        UniqueGlyphEntry blank_entry;
        blank_entry.weight = kReservedBlankWeight;
        if (grid.is_bitmap_hires) {
            blank_entry.representative_screen_color = State::packScreenColor(grid.alpha_matte_color, grid.alpha_matte_color);
        }
        glyph_to_id.emplace(0ULL, 0);
        unique_glyphs.push_back(blank_entry);
    }

    std::vector<int> placement_sub_ids(static_cast<size_t>(total_placements * tile_area), 0);
    for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
        const SolvedPlacement& placement = placements[static_cast<size_t>(placement_index)];
        if (!placement.active) {
            continue;
        }
        for (int sub = 0; sub < tile_area; ++sub) {
            const State::CharGlyph& glyph = placement.sub_glyphs[static_cast<size_t>(sub)];
            uint64_t key = 0ULL;
            std::memcpy(&key, glyph.data(), sizeof(uint64_t));

            const auto found = glyph_to_id.find(key);
            int glyph_id = 0;
            if (found != glyph_to_id.end()) {
                glyph_id = found->second;
            } else {
                glyph_id = static_cast<int>(unique_glyphs.size());
                glyph_to_id.emplace(key, glyph_id);
                UniqueGlyphEntry entry;
                entry.glyph = glyph;
                unique_glyphs.push_back(entry);
            }
            UniqueGlyphEntry& unique_entry = unique_glyphs[static_cast<size_t>(glyph_id)];
            if (unique_entry.weight < kReservedBlankWeight) {
                unique_entry.weight++;
            }
            if (grid.is_text_multicolor) {
                unique_entry.multicolor_fg_histogram[static_cast<size_t>(placement.foreground & kMulticolorColorMask)]++;
            } else if (grid.is_bitmap_multicolor) {
                unique_entry.multicolor_fg_histogram[static_cast<size_t>(placement.foreground & kColorNibbleMask)]++;
            }
            if (grid.is_bitmap) {
                unique_entry.vmx_hi_histogram[static_cast<size_t>(
                    (static_cast<unsigned int>(placement.screen_color) >> 4U) & kColorNibbleMask)]++;
                unique_entry.vmx_lo_histogram[static_cast<size_t>(placement.screen_color & kColorNibbleMask)]++;
            }
            placement_sub_ids[static_cast<size_t>((placement_index * tile_area) + sub)] = glyph_id;
        }
    }

    if (unique_glyphs.empty()) {
        unique_glyphs.push_back(UniqueGlyphEntry { });
    }

    if (grid.is_multicolor_geometry || grid.is_bitmap) {
        const int fg_limit = grid.is_text_multicolor ? 8 : kColorCount;
        for (UniqueGlyphEntry& unique_entry : unique_glyphs) {
            if (grid.is_multicolor_geometry) {
                int best_fg = 0;
                int best_count = -1;
                for (int color = 0; color < fg_limit; ++color) {
                    if (unique_entry.multicolor_fg_histogram[static_cast<size_t>(color)] > best_count) {
                        best_count = unique_entry.multicolor_fg_histogram[static_cast<size_t>(color)];
                        best_fg = color;
                    }
                }
                unique_entry.representative_fg = static_cast<uint8_t>(best_fg);
            }
            if (grid.is_bitmap) {
                int best_hi = 1;
                int best_hi_count = 0;
                int best_lo = 0;
                int best_lo_count = 0;
                for (int color = 0; color < kColorCount; ++color) {
                    if (unique_entry.vmx_hi_histogram[static_cast<size_t>(color)] > best_hi_count) {
                        best_hi_count = unique_entry.vmx_hi_histogram[static_cast<size_t>(color)];
                        best_hi = color;
                    }
                    if (unique_entry.vmx_lo_histogram[static_cast<size_t>(color)] > best_lo_count) {
                        best_lo_count = unique_entry.vmx_lo_histogram[static_cast<size_t>(color)];
                        best_lo = color;
                    }
                }
                if (best_hi_count > 0 || best_lo_count > 0) {
                    unique_entry.representative_screen_color = State::packScreenColor(
                        static_cast<uint8_t>(best_hi),
                        static_cast<uint8_t>(best_lo));
                }
            }
        }
    }

    const int unique_count = static_cast<int>(unique_glyphs.size());
    stats.uniqueCharsBeforeMerge = unique_count;

    if (unique_count <= char_limit || !options.forceFitCharLimit) {
        const int final_count = std::min(unique_count, char_limit);
        stats.exceededCharLimit = (unique_count > char_limit);
        stats.finalCharCount = final_count;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(grid.is_bitmap ? final_count : 256);
        for (int glyph_id = 0; glyph_id < final_count; ++glyph_id) {
            std::copy_n(
                unique_glyphs[static_cast<size_t>(glyph_id)].glyph.data(),
                8U,
                charset.data() + (static_cast<size_t>(glyph_id) * 8U));
        }
        for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
            SolvedPlacement& placement = placements[static_cast<size_t>(placement_index)];
            if (!placement.active) {
                continue;
            }
            for (int sub = 0; sub < tile_area; ++sub) {
                const int glyph_id = placement_sub_ids[static_cast<size_t>((placement_index * tile_area) + sub)];
                placement.sub_physical_chars[static_cast<size_t>(sub)] = static_cast<uint16_t>(
                    std::min(glyph_id, final_count - 1));
            }
        }
        return charset;
    }

    std::vector<int> survivors;
    const std::vector<int> glyph_id_remap = MergeGlyphsToBudget(
        unique_glyphs,
        char_limit,
        grid,
        resolved_bg,
        grid.palette,
        survivors);
    const int final_count = static_cast<int>(survivors.size());
    stats.finalCharCount = final_count;
    stats.mergedCharsCount = unique_count - final_count;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(grid.is_bitmap ? std::max(1, final_count) : 256);
    for (int slot = 0; slot < final_count; ++slot) {
        const int original_glyph_id = survivors[static_cast<size_t>(slot)];
        std::copy_n(
            unique_glyphs[static_cast<size_t>(original_glyph_id)].glyph.data(),
            8U,
            charset.data() + (static_cast<size_t>(slot) * 8U));
    }
    const uint16_t blank_physical_slot = static_cast<uint16_t>(glyph_id_remap[0]);
    for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
        SolvedPlacement& placement = placements[static_cast<size_t>(placement_index)];
        if (!placement.active) {
            std::fill(placement.sub_physical_chars.begin(), placement.sub_physical_chars.end(), blank_physical_slot);
            continue;
        }
        for (int sub = 0; sub < tile_area; ++sub) {
            const int glyph_id = placement_sub_ids[static_cast<size_t>((placement_index * tile_area) + sub)];
            placement.sub_physical_chars[static_cast<size_t>(sub)] = static_cast<uint16_t>(
                glyph_id_remap[static_cast<size_t>(glyph_id)]);
        }
    }
    return charset;
}

// Pass 4: Packs ECM 0xC0 bank bits, Text Multicolor | 0x08U Color RAM flags, and Bitmap
// Screen RAM (`(VmxHi << 4) | VmxLo`) into WxH arbitrary tiles, deduplicates/merges down
// to `State::maxAllowedTiles(characterMode)`, and commits all buffers atomically into `State`.
[[nodiscard]] vchar64::Result<vchar64::ImageConversionOutput> BuildTilesAndCommitState(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const vchar64::ImageConversionOptions& options,
    const QString& document_name,
    const State::CharsetBuffer& charset,
    const std::vector<SolvedPlacement>& placements,
    uint8_t solved_global_screen_color,
    vchar64::ImageConversionStats stats)
{
    const int tile_area = grid.tile_width * grid.tile_height;
    const int total_placements = grid.map_width * grid.map_height;
    const int max_allowed_tiles = State::maxAllowedTiles(options.characterMode);
    const size_t row_bytes = static_cast<size_t>(tile_area) * sizeof(uint16_t);
    const uint8_t inactive_screen_color = grid.is_bitmap_hires
        ? State::packScreenColor(grid.alpha_matte_color, grid.alpha_matte_color)
        : State::kDefaultScreenColor;

    State::MapBuffer map_cells(static_cast<size_t>(total_placements), 0U);
    State::ColorMapBuffer color_cells(static_cast<size_t>(total_placements), stats.resolvedGlobalForeground);
    State::ScreenColorMapBuffer screen_color_cells;
    if (grid.is_bitmap) {
        const uint8_t default_map_screen_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? solved_global_screen_color
            : inactive_screen_color;
        screen_color_cells.assign(static_cast<size_t>(total_placements), default_map_screen_color);
    }

    std::vector<UniqueTileEntry> unique_tiles;
    std::vector<int> placement_tile_ids(static_cast<size_t>(total_placements), 0);

    std::unordered_map<std::string, int> tile_to_id;
    if (options.deduplicateTiles) {
        tile_to_id.reserve(static_cast<size_t>(std::min(total_placements, 2048)));
    } else {
        unique_tiles.reserve(static_cast<size_t>(total_placements));
    }

    int inactive_placements = 0;
    uint16_t blank_char_entry = 0U;
    for (const SolvedPlacement& placement : placements) {
        if (!placement.active) {
            if (inactive_placements == 0) {
                blank_char_entry = grid.is_ecm
                    ? static_cast<uint16_t>(placement.sub_physical_chars[0] & kEcmPhysicalMask)
                    : placement.sub_physical_chars[0];
            }
            ++inactive_placements;
        }
    }
    const bool has_inactive_placements = inactive_placements > 0;

    if (has_inactive_placements) {
        // Reserve tile 0 as an all-blank tile referencing the bank-0 blank glyph so
        // unselected full-canvas cells render background $D021 (or alphaMatteColor in Bitmap_HR).
        std::vector<uint16_t> blank_row_chars(static_cast<size_t>(tile_area), blank_char_entry);
        const uint8_t blank_gated_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? stats.resolvedGlobalForeground
            : State::TILE_COLORS_DEFAULT;
        const uint8_t blank_gated_screen_color = (grid.is_bitmap && options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? inactive_screen_color
            : State::kDefaultScreenColor;
        const uint8_t blank_visual_screen_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? solved_global_screen_color
            : inactive_screen_color;
        if (options.deduplicateTiles) {
            std::string blank_key;
            blank_key.resize(row_bytes + 2U);
            std::memcpy(blank_key.data(), blank_row_chars.data(), row_bytes);
            blank_key[row_bytes] = static_cast<char>(blank_gated_color);
            blank_key[row_bytes + 1U] = static_cast<char>(blank_gated_screen_color);
            tile_to_id.emplace(std::move(blank_key), 0);
        }
        unique_tiles.push_back(UniqueTileEntry {
            std::move(blank_row_chars),
            blank_gated_color,
            blank_gated_screen_color,
            stats.resolvedGlobalForeground,
            blank_visual_screen_color,
            kReservedBlankWeight,
        });
    }

    for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
        const SolvedPlacement& placement = placements[static_cast<size_t>(placement_index)];
        const uint8_t encoded_fg = grid.is_text_multicolor
            ? static_cast<uint8_t>((placement.foreground & kMulticolorColorMask) | kMulticolorBit3Flag)
            : static_cast<uint8_t>(placement.foreground & kColorNibbleMask);
        if (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR && placement.active) {
            color_cells[static_cast<size_t>(placement_index)] = encoded_fg;
            if (grid.is_bitmap) {
                screen_color_cells[static_cast<size_t>(placement_index)] = placement.screen_color;
            }
        }
        if (!placement.active) {
            continue;
        }

        std::vector<uint16_t> row_chars(static_cast<size_t>(tile_area));
        for (int sub = 0; sub < tile_area; ++sub) {
            row_chars[static_cast<size_t>(sub)] = grid.is_ecm
                ? static_cast<uint16_t>((placement.sub_banks[static_cast<size_t>(sub)] & kEcmBankMask)
                      | (placement.sub_physical_chars[static_cast<size_t>(sub)] & kEcmPhysicalMask))
                : placement.sub_physical_chars[static_cast<size_t>(sub)];
        }
        const uint8_t gated_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? encoded_fg
            : State::TILE_COLORS_DEFAULT;
        const uint8_t gated_screen_color = (grid.is_bitmap && options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? placement.screen_color
            : State::kDefaultScreenColor;
        const uint8_t visual_foreground = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? stats.resolvedGlobalForeground
            : encoded_fg;
        const uint8_t visual_screen_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? solved_global_screen_color
            : placement.screen_color;

        if (!options.deduplicateTiles) {
            placement_tile_ids[static_cast<size_t>(placement_index)] = static_cast<int>(unique_tiles.size());
            unique_tiles.push_back(UniqueTileEntry {
                std::move(row_chars),
                gated_color,
                gated_screen_color,
                visual_foreground,
                visual_screen_color,
                1,
            });
            continue;
        }

        std::string key;
        key.resize(row_bytes + 2U);
        std::memcpy(key.data(), row_chars.data(), row_bytes);
        key[row_bytes] = static_cast<char>(gated_color);
        key[row_bytes + 1U] = static_cast<char>(gated_screen_color);

        const auto found = tile_to_id.find(key);
        int tile_id = 0;
        if (found != tile_to_id.end()) {
            tile_id = found->second;
        } else {
            tile_id = static_cast<int>(unique_tiles.size());
            tile_to_id.emplace(std::move(key), tile_id);
            unique_tiles.push_back(UniqueTileEntry {
                std::move(row_chars),
                gated_color,
                gated_screen_color,
                visual_foreground,
                visual_screen_color,
                0,
            });
        }
        if (unique_tiles[static_cast<size_t>(tile_id)].weight < kReservedBlankWeight) {
            unique_tiles[static_cast<size_t>(tile_id)].weight++;
        }
        placement_tile_ids[static_cast<size_t>(placement_index)] = tile_id;
    }

    if (unique_tiles.empty()) {
        unique_tiles.push_back(UniqueTileEntry {
            std::vector<uint16_t>(static_cast<size_t>(tile_area), 0U),
            State::TILE_COLORS_DEFAULT,
            State::kDefaultScreenColor,
            stats.resolvedGlobalForeground,
            solved_global_screen_color,
            1,
        });
    }

    const int unique_tile_count = static_cast<int>(unique_tiles.size());
    stats.uniqueTilesBeforeMerge = unique_tile_count;

    int final_tile_count = 0;
    std::vector<uint16_t> tile_table;
    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    State::TileScreenColorsBuffer tile_screen_colors = grid.is_bitmap
        ? State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles)
        : State::TileScreenColorsBuffer { };

    if (unique_tile_count > max_allowed_tiles && options.deduplicateTiles && options.forceFitTileLimit) {
        std::vector<int> survivors;
        const bool color_agnostic = (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR);
        const std::vector<int> tile_id_remap = MergeTilesToBudget(
            unique_tiles,
            tile_area,
            max_allowed_tiles,
            charset,
            grid,
            resolved_bg,
            color_agnostic,
            grid.palette,
            survivors);
        final_tile_count = static_cast<int>(survivors.size());
        stats.mergedTilesCount = unique_tile_count - final_tile_count;
        tile_table.resize(static_cast<size_t>(final_tile_count) * static_cast<size_t>(tile_area));
        for (int slot = 0; slot < final_tile_count; ++slot) {
            const UniqueTileEntry& tile = unique_tiles[static_cast<size_t>(survivors[static_cast<size_t>(slot)])];
            std::copy_n(
                tile.row_chars.data(),
                static_cast<size_t>(tile_area),
                tile_table.data() + (static_cast<size_t>(slot) * static_cast<size_t>(tile_area)));
            tile_colors[static_cast<size_t>(slot)] = tile.gated_color;
            if (grid.is_bitmap) {
                tile_screen_colors[static_cast<size_t>(slot)] = tile.gated_screen_color;
            }
        }
        for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
            const int tile_id = placements[static_cast<size_t>(placement_index)].active
                ? placement_tile_ids[static_cast<size_t>(placement_index)]
                : 0;
            map_cells[static_cast<size_t>(placement_index)] = static_cast<uint16_t>(
                tile_id_remap[static_cast<size_t>(tile_id)]);
        }
    } else {
        stats.exceededTileLimit = (unique_tile_count > max_allowed_tiles);
        final_tile_count = std::min(unique_tile_count, max_allowed_tiles);
        tile_table.resize(static_cast<size_t>(final_tile_count) * static_cast<size_t>(tile_area));
        for (int tile_id = 0; tile_id < final_tile_count; ++tile_id) {
            const UniqueTileEntry& tile = unique_tiles[static_cast<size_t>(tile_id)];
            std::copy_n(
                tile.row_chars.data(),
                static_cast<size_t>(tile_area),
                tile_table.data() + (static_cast<size_t>(tile_id) * static_cast<size_t>(tile_area)));
            tile_colors[static_cast<size_t>(tile_id)] = tile.gated_color;
            if (grid.is_bitmap) {
                tile_screen_colors[static_cast<size_t>(tile_id)] = tile.gated_screen_color;
            }
        }
        for (int placement_index = 0; placement_index < total_placements; ++placement_index) {
            if (placements[static_cast<size_t>(placement_index)].active) {
                const int tile_id = placement_tile_ids[static_cast<size_t>(placement_index)];
                map_cells[static_cast<size_t>(placement_index)] = static_cast<uint16_t>(
                    std::min(tile_id, final_tile_count - 1));
            }
        }
    }

    stats.finalTileCount = final_tile_count;

    auto state = std::make_unique<State>();
    state->setLoadedFilenameDirect(document_name);

    State::TileProperties tile_properties;
    tile_properties.size = QSize(grid.tile_width, grid.tile_height);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_properties.tileCount = final_tile_count;

    std::vector<State::MapBuffer> maps;
    maps.push_back(std::move(map_cells));
    std::vector<State::ColorMapBuffer> color_maps;
    color_maps.push_back(std::move(color_cells));
    std::vector<State::ScreenColorMapBuffer> screen_color_maps;
    if (grid.is_bitmap) {
        screen_color_maps.push_back(std::move(screen_color_cells));
    }

    if (!state->assignImportedBuffers(
            charset,
            tile_colors,
            QSize(grid.map_width, grid.map_height),
            std::move(maps),
            std::move(color_maps),
            tile_properties,
            std::move(tile_table),
            options.characterMode,
            std::move(tile_screen_colors),
            std::move(screen_color_maps))) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit converted buffers into State"));
    }

    state->setForegroundColorModeDirect(options.foregroundColorMode);
    state->setPenColorDirect(State::PEN_BACKGROUND, stats.resolvedBgColors[0]);
    state->setPenColorDirect(State::PEN_MULTICOLOR1, stats.resolvedBgColors[1]);
    state->setPenColorDirect(State::PEN_MULTICOLOR2, stats.resolvedBgColors[2]);
    state->setPenColorDirect(State::PEN_BACKGROUND3, stats.resolvedBgColors[3]);
    state->setPenColorDirect(State::PEN_FOREGROUND, stats.resolvedGlobalForeground);
    state->clearUndoStack();

    vchar64::ImageConversionOutput output;
    output.state = std::move(state);
    output.stats = stats;
    return vchar64::Result<vchar64::ImageConversionOutput>::ok(std::move(output));
}

// Shared conversion pipeline (Passes 1-4) operating on a normalized sample grid.
// `sample_indices` is non-null only for indexed inputs (such as Koala bitmaps).
[[nodiscard]] vchar64::Result<vchar64::ImageConversionOutput> ConvertSampleGridToState(
    const std::vector<RgbPixel>& sample_rgb,
    const std::vector<uint8_t>* sample_indices,
    int chars_width,
    int chars_height,
    int cell_pixel_width,
    const vchar64::ImageConversionOptions& options,
    const QString& document_name,
    const PaletteInfo& palette)
{
    if (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::UnsupportedFormat,
            QStringLiteral("Per-character-definition foreground color mode is not supported by image import"));
    }

    const bool is_text_multicolor = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR);
    const bool is_ecm = (options.characterMode == State::CHARACTER_MODE_EXTENDED_COLOR);
    const bool is_bitmap_hires = (options.characterMode == State::CHARACTER_MODE_BITMAP_HIRES);
    const bool is_bitmap_multicolor = (options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_bitmap = is_bitmap_hires || is_bitmap_multicolor;
    const bool is_multicolor_geometry = is_text_multicolor || is_bitmap_multicolor;
    const int tile_width = std::clamp(options.tileSize.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(options.tileSize.height(), 1, State::MAX_TILE_HEIGHT);
    const int tile_area = tile_width * tile_height;

    const QRect full_char_rect(0, 0, chars_width, chars_height);
    const QRect crop_rect = options.sourceCharRegion.isNull()
        ? full_char_rect
        : options.sourceCharRegion.normalized().intersected(full_char_rect);
    if (crop_rect.isEmpty()) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cropped character region is empty or outside canvas bounds"));
    }

    const int map_width = options.preserveFullCanvasMap
        ? ((chars_width + tile_width - 1) / tile_width)
        : ((crop_rect.width() + tile_width - 1) / tile_width);
    const int map_height = options.preserveFullCanvasMap
        ? ((chars_height + tile_height - 1) / tile_height)
        : ((crop_rect.height() + tile_height - 1) / tile_height);

    if (map_width <= 0 || map_height <= 0 || map_width > State::kMaxMapDim || map_height > State::kMaxMapDim) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Output map dimensions (%1x%2) out of bounds").arg(map_width).arg(map_height));
    }

    const vchar64::ColorDistanceMetric rgb_metric = (options.colorMetric == vchar64::ColorDistanceMetric::kPaletteCycle
                                                        || options.colorMetric == vchar64::ColorDistanceMetric::kNeighbor)
        ? vchar64::ColorDistanceMetric::kPerceptualLab
        : options.colorMetric;

    // Strictly restrict Text MC Koala cell heuristics to CHARACTER_MODE_MULTICOLOR so
    // indexed Bitmap Multicolor conversions are never hijacked by Text MC 0..7 color rules.
    const bool use_koala_cell_path = (sample_indices != nullptr)
        && is_text_multicolor
        && (tile_width == 1)
        && (tile_height == 1)
        && (options.foregroundColorMode != State::FOREGROUND_COLOR_GLOBAL)
        && (options.colorMetric == vchar64::ColorDistanceMetric::kLuminance
            || options.colorMetric == vchar64::ColorDistanceMetric::kPaletteCycle
            || options.colorMetric == vchar64::ColorDistanceMetric::kNeighbor);

    const bool skip_lab_precompute = use_koala_cell_path
        && (options.ditherMode == vchar64::ImageDitherMode::kNone || options.ditherStrength <= 0);
    std::vector<LabColor> sample_lab;
    if (rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab && !skip_lab_precompute) {
        sample_lab.resize(sample_rgb.size());
        for (size_t pixel_index = 0U; pixel_index < sample_rgb.size(); ++pixel_index) {
            const RgbPixel& pixel = sample_rgb[pixel_index];
            sample_lab[pixel_index] = RgbToLab(pixel.r, pixel.g, pixel.b);
        }
    }

    const SampleGrid grid {
        sample_rgb,
        sample_lab.empty() ? nullptr : &sample_lab,
        sample_indices,
        chars_width,
        chars_height,
        cell_pixel_width,
        chars_width * cell_pixel_width,
        crop_rect,
        options.preserveFullCanvasMap ? 0 : crop_rect.x(),
        options.preserveFullCanvasMap ? 0 : crop_rect.y(),
        map_width,
        map_height,
        tile_width,
        tile_height,
        is_multicolor_geometry,
        is_text_multicolor,
        is_ecm,
        is_bitmap_hires,
        is_bitmap_multicolor,
        is_bitmap,
        options.alphaMatteColor,
        palette,
        rgb_metric,
    };

    const std::array<int, kColorCount> crop_histogram = BuildCropColorHistogram(grid, options.colorMetric);
    std::array<uint8_t, 4> resolved_bg = ResolveSharedRegisters(crop_histogram, options);

    const int total_placements = map_width * map_height;
    std::vector<SolvedPlacement> placements(static_cast<size_t>(total_placements));
    for (int tile_y = 0; tile_y < map_height; ++tile_y) {
        for (int tile_x = 0; tile_x < map_width; ++tile_x) {
            SolvedPlacement& placement = placements[static_cast<size_t>((tile_y * map_width) + tile_x)];
            placement.sub_banks.assign(static_cast<size_t>(tile_area), 0U);
            placement.sub_glyphs.resize(static_cast<size_t>(tile_area));
            placement.sub_physical_chars.assign(static_cast<size_t>(tile_area), 0U);

            const int base_char_x = grid.origin_char_x + (tile_x * tile_width);
            const int base_char_y = grid.origin_char_y + (tile_y * tile_height);
            placement.active = !options.preserveFullCanvasMap
                || QRect(base_char_x, base_char_y, tile_width, tile_height).intersects(crop_rect);
        }
    }

    uint8_t solved_global_fg = is_text_multicolor
        ? static_cast<uint8_t>(options.manualGlobalForeground & kMulticolorColorMask)
        : static_cast<uint8_t>(options.manualGlobalForeground & kColorNibbleMask);
    uint8_t solved_global_screen_color = State::packScreenColor(resolved_bg[1], resolved_bg[2]);

    if (is_bitmap_hires) {
        if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
            if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
                resolved_bg[1] = static_cast<uint8_t>(options.manualBgColors[1] & kColorNibbleMask);
                resolved_bg[2] = static_cast<uint8_t>(options.manualBgColors[2] & kColorNibbleMask);
            } else {
                const BitmapHiResPair global_pair = SolveGlobalBitmapHiResPair(grid, crop_histogram);
                resolved_bg[1] = global_pair.vmx_hi;
                resolved_bg[2] = global_pair.vmx_lo;
            }
            solved_global_screen_color = State::packScreenColor(resolved_bg[1], resolved_bg[2]);
        }
    } else if (is_bitmap_multicolor) {
        if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
            if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
                resolved_bg[1] = static_cast<uint8_t>(options.manualBgColors[1] & kColorNibbleMask);
                resolved_bg[2] = static_cast<uint8_t>(options.manualBgColors[2] & kColorNibbleMask);
                solved_global_fg = static_cast<uint8_t>(options.manualGlobalForeground & kColorNibbleMask);
            } else {
                const BitmapMulticolorTriplet global_triplet = SolveGlobalBitmapMulticolorTriplet(
                    grid, crop_histogram, resolved_bg[0]);
                resolved_bg[1] = global_triplet.vmx_hi;
                resolved_bg[2] = global_triplet.vmx_lo;
                solved_global_fg = global_triplet.cmx_lo;
            }
            solved_global_screen_color = State::packScreenColor(resolved_bg[1], resolved_bg[2]);
        }
    } else if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL
        && options.registerMode != vchar64::RegisterSelectionMode::kManual) {
        solved_global_fg = SolveGlobalForeground(grid, resolved_bg);
    }

    std::vector<int> koala_high_colors(static_cast<size_t>(total_placements), -1);
    SolveTilePlacements(
        grid,
        resolved_bg,
        options,
        solved_global_fg,
        solved_global_screen_color,
        use_koala_cell_path,
        placements,
        koala_high_colors);

    QuantizePlacementsToGlyphs(grid, resolved_bg, options, use_koala_cell_path, koala_high_colors, placements);

    vchar64::ImageConversionStats stats;
    stats.mapSizeChars = QSize(map_width * tile_width, map_height * tile_height);
    stats.mapSizeTiles = QSize(map_width, map_height);
    stats.resolvedBgColors = resolved_bg;

    uint8_t raw_global_fg = 1U;
    if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
        raw_global_fg = solved_global_fg;
    } else if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
        raw_global_fg = options.manualGlobalForeground;
    } else {
        std::array<int, kColorCount> foreground_counts { };
        for (const SolvedPlacement& placement : placements) {
            if (placement.active) {
                foreground_counts[static_cast<size_t>(placement.foreground & kColorNibbleMask)]++;
            }
        }
        int top_fg = is_text_multicolor ? 0 : 1;
        int top_count = -1;
        for (int color = 0; color < kColorCount; ++color) {
            if (foreground_counts[static_cast<size_t>(color)] > top_count) {
                top_count = foreground_counts[static_cast<size_t>(color)];
                top_fg = color;
            }
        }
        raw_global_fg = static_cast<uint8_t>(top_fg);
    }
    stats.resolvedGlobalForeground = is_text_multicolor
        ? static_cast<uint8_t>((raw_global_fg & kMulticolorColorMask) | kMulticolorBit3Flag)
        : static_cast<uint8_t>(raw_global_fg & kColorNibbleMask);

    const State::CharsetBuffer charset = BuildCharsetFromPlacements(grid, resolved_bg, options, placements, stats);

    return BuildTilesAndCommitState(
        grid,
        resolved_bg,
        options,
        document_name,
        charset,
        placements,
        solved_global_screen_color,
        stats);
}

} // namespace

namespace vchar64 {

IndexedC64Image decodeKoalaToIndexed(const StateImport::KoalaBitmap& koala)
{
    IndexedC64Image indexed;
    indexed.width = kKoalaWidth;
    indexed.height = kKoalaHeight;
    indexed.doubleWidePixels = true;
    indexed.pixels.resize(static_cast<size_t>(kKoalaWidth * kKoalaHeight), 0U);

    const uint8_t bg_color = static_cast<uint8_t>(koala.backgroundColor & kColorNibbleMask);

    for (int row = 0; row < kKoalaRows; ++row) {
        for (int col = 0; col < kKoalaColumns; ++col) {
            const size_t cell = static_cast<size_t>((row * kKoalaColumns) + col);
            const uint8_t screen_high = static_cast<uint8_t>(
                (static_cast<unsigned int>(koala.screenRam[cell]) >> 4U) & kColorNibbleMask);
            const uint8_t screen_low = static_cast<uint8_t>(koala.screenRam[cell] & kColorNibbleMask);
            const uint8_t color_ram_value = static_cast<uint8_t>(koala.colorRam[cell] & kColorNibbleMask);

            for (int local_y = 0; local_y < 8; ++local_y) {
                const uint8_t bitmap_byte = koala.bitmap[(cell * 8U) + static_cast<size_t>(local_y)];
                for (int pair = 0; pair < 4; ++pair) {
                    const unsigned int shift = static_cast<unsigned int>(6 - (pair * 2));
                    const unsigned int bits = (static_cast<unsigned int>(bitmap_byte) >> shift) & 0x03U;
                    uint8_t color_index = bg_color;
                    switch (bits) {
                    case 1U:
                        color_index = screen_high;
                        break;
                    case 2U:
                        color_index = screen_low;
                        break;
                    case 3U:
                        color_index = color_ram_value;
                        break;
                    default:
                        color_index = bg_color;
                        break;
                    }
                    const size_t dst_index = static_cast<size_t>(
                        ((row * 8) + local_y) * kKoalaWidth + (col * 4) + pair);
                    indexed.pixels[dst_index] = color_index;
                }
            }
        }
    }
    return indexed;
}

Result<QImage> prepareSourcePreviewImage(
    const QImage& source,
    const ImageConversionOptions& options)
{
    ImageConversionOptions effective_options = options;
    if (effective_options.petsciiMode) {
        effective_options.characterMode = State::CHARACTER_MODE_HIRES;
        effective_options.doubleWideSourcePixels = false;
        effective_options.tileSize = QSize(1, 1);
    }
    TargetCanvasGeometry unused_geometry;
    return PrepareAdjustedCanvas(source, effective_options, unused_geometry);
}

Result<QImage> renderIndexedPreviewImage(const IndexedC64Image& indexed)
{
    if (indexed.width <= 0 || indexed.height <= 0) {
        return Result<QImage>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image has non-positive dimensions"));
    }
    if (indexed.width > (kMaxOutputCharsPerAxis * 8) || indexed.height > (kMaxOutputCharsPerAxis * 8)) {
        return Result<QImage>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image exceeds maximum preview bounds"));
    }

    const int64_t expected_pixels = static_cast<int64_t>(indexed.width) * static_cast<int64_t>(indexed.height);
    if (static_cast<int64_t>(indexed.pixels.size()) != expected_pixels) {
        return Result<QImage>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image pixel count (%1) does not match %2x%3")
                .arg(indexed.pixels.size())
                .arg(indexed.width)
                .arg(indexed.height));
    }

    QImage image(indexed.width, indexed.height, QImage::Format_ARGB32);
    if (image.isNull()) {
        return Result<QImage>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to allocate indexed preview image"));
    }

    for (int row = 0; row < indexed.height; ++row) {
        QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(image.scanLine(row)));
        for (int col = 0; col < indexed.width; ++col) {
            const uint8_t color_index = indexed.pixels[static_cast<size_t>((row * indexed.width) + col)];
            dst_line[col] = Palette::getColor(static_cast<int>(color_index & kColorNibbleMask)).rgba();
        }
    }

    image.setDevicePixelRatio(1.0);
    return Result<QImage>::ok(std::move(image));
}

Result<ImageConversionOutput> convertImageToState(
    const QImage& source,
    const ImageConversionOptions& options,
    const QString& document_name)
{
    ImageConversionOptions effective_options = options;
    if (effective_options.petsciiMode) {
        effective_options.characterMode = State::CHARACTER_MODE_HIRES;
        effective_options.doubleWideSourcePixels = false;
        effective_options.tileSize = QSize(1, 1);
    }

    TargetCanvasGeometry geometry;
    const Result<QImage> canvas_result = PrepareAdjustedCanvas(source, effective_options, geometry);
    if (!canvas_result.isOk()) {
        return Result<ImageConversionOutput>::err(canvas_result.error().code, canvas_result.error().detail);
    }
    const QImage& canvas = canvas_result.value();

    const PaletteInfo palette = BuildActivePaletteInfo();
    const bool is_multicolor_geometry = (effective_options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || effective_options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const int sample_cell_width = is_multicolor_geometry ? 4 : 8;
    const int grid_width = geometry.chars_width * sample_cell_width;
    const int grid_height = geometry.chars_height * 8;

    std::vector<RgbPixel> sample_rgb(static_cast<size_t>(grid_width * grid_height));
    if (is_multicolor_geometry && geometry.cell_pixel_width == 8) {
        // Box-average each 2-pixel horizontal pair so 8-px/char display sources downsample cleanly to 4x8 MC fat pixels.
        for (int row = 0; row < grid_height; ++row) {
            const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(canvas.constScanLine(row)));
            for (int col = 0; col < grid_width; ++col) {
                const QRgb left_pixel = line[col * 2];
                const QRgb right_pixel = line[(col * 2) + 1];
                sample_rgb[static_cast<size_t>((row * grid_width) + col)] = RgbPixel {
                    static_cast<uint8_t>((qRed(left_pixel) + qRed(right_pixel) + 1) / 2),
                    static_cast<uint8_t>((qGreen(left_pixel) + qGreen(right_pixel) + 1) / 2),
                    static_cast<uint8_t>((qBlue(left_pixel) + qBlue(right_pixel) + 1) / 2),
                };
            }
        }
    } else {
        for (int row = 0; row < grid_height; ++row) {
            const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(canvas.constScanLine(row)));
            for (int col = 0; col < grid_width; ++col) {
                const QRgb pixel = line[col];
                sample_rgb[static_cast<size_t>((row * grid_width) + col)] = RgbPixel {
                    static_cast<uint8_t>(qRed(pixel)),
                    static_cast<uint8_t>(qGreen(pixel)),
                    static_cast<uint8_t>(qBlue(pixel)),
                };
            }
        }
    }

    if (options.petsciiMode) {
        EnsurePetsciiRomsRegistered();

        const QRect full_char_rect(0, 0, geometry.chars_width, geometry.chars_height);
        const QRect crop_rect = options.sourceCharRegion.isNull()
            ? full_char_rect
            : options.sourceCharRegion.normalized().intersected(full_char_rect);
        if (crop_rect.isEmpty()) {
            return Result<ImageConversionOutput>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Cropped character region is empty or outside canvas bounds"));
        }

        const int map_width = options.preserveFullCanvasMap ? geometry.chars_width : crop_rect.width();
        const int map_height = options.preserveFullCanvasMap ? geometry.chars_height : crop_rect.height();
        if (map_width <= 0 || map_height <= 0 || map_width > State::kMaxMapDim || map_height > State::kMaxMapDim) {
            return Result<ImageConversionOutput>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Output map dimensions (%1x%2) out of bounds").arg(map_width).arg(map_height));
        }

        std::vector<uint8_t> rom_charset;
        if (options.customFixedCharset.size() == static_cast<size_t>(State::CHAR_BUFFER_SIZE)) {
            rom_charset = options.customFixedCharset;
        } else {
            const QString resource_path = options.petsciiLowercase
                ? QStringLiteral(":/res/c64-chargen-lowercase.bin")
                : QStringLiteral(":/res/c64-chargen-uppercase.bin");
            QFile rom_file(resource_path);
            if (!rom_file.open(QIODevice::ReadOnly)) {
                return Result<ImageConversionOutput>::err(
                    ErrorCode::FileOpenFailed,
                    QStringLiteral("Unable to load C64 PETSCII ROM charset '%1'").arg(resource_path));
            }
            const QByteArray rom_bytes = rom_file.read(State::CHAR_BUFFER_SIZE);
            if (rom_bytes.size() < State::CHAR_BUFFER_SIZE) {
                return Result<ImageConversionOutput>::err(
                    ErrorCode::FileTooSmall,
                    QStringLiteral("Truncated C64 PETSCII ROM charset '%1'").arg(resource_path));
            }
            rom_charset.assign(
                reinterpret_cast<const uint8_t*>(rom_bytes.constData()),
                reinterpret_cast<const uint8_t*>(rom_bytes.constData()) + State::CHAR_BUFFER_SIZE);
        }

        const ColorDistanceMetric effective_metric = (options.colorMetric == ColorDistanceMetric::kPaletteCycle
                                                         || options.colorMetric == ColorDistanceMetric::kNeighbor)
            ? ColorDistanceMetric::kPerceptualLab
            : options.colorMetric;

        const int crop_start_x = crop_rect.x();
        const int crop_start_y = crop_rect.y();
        const int crop_width = crop_rect.width();
        const int crop_height = crop_rect.height();
        const int crop_pixel_width = crop_width * 8;
        const int crop_pixel_height = crop_height * 8;
        const bool use_lab = (effective_metric == ColorDistanceMetric::kPerceptualLab);

        std::vector<LabColor> crop_lab;
        if (use_lab) {
            crop_lab.resize(static_cast<size_t>(crop_pixel_width) * static_cast<size_t>(crop_pixel_height));
            for (int row = 0; row < crop_pixel_height; ++row) {
                const int src_y = (crop_start_y * 8) + row;
                const size_t src_row_offset = (static_cast<size_t>(src_y) * static_cast<size_t>(grid_width))
                    + static_cast<size_t>(crop_start_x * 8);
                const size_t dst_row_offset = static_cast<size_t>(row) * static_cast<size_t>(crop_pixel_width);
                for (int col = 0; col < crop_pixel_width; ++col) {
                    const RgbPixel& pixel = sample_rgb[src_row_offset + static_cast<size_t>(col)];
                    crop_lab[dst_row_offset + static_cast<size_t>(col)] = RgbToLab(pixel.r, pixel.g, pixel.b);
                }
            }
        }

        uint8_t bg_color = static_cast<uint8_t>(options.manualBgColors[0] & kColorNibbleMask);
        if (options.registerMode != RegisterSelectionMode::kManual) {
            std::array<uint64_t, kColorCount> color_histogram { };
            for (int row = 0; row < crop_pixel_height; ++row) {
                const int src_y = (crop_start_y * 8) + row;
                const size_t src_row_offset = (static_cast<size_t>(src_y) * static_cast<size_t>(grid_width))
                    + static_cast<size_t>(crop_start_x * 8);
                const size_t lab_row_offset = static_cast<size_t>(row) * static_cast<size_t>(crop_pixel_width);
                for (int col = 0; col < crop_pixel_width; ++col) {
                    const RgbPixel& pixel = sample_rgb[src_row_offset + static_cast<size_t>(col)];
                    const LabColor* const lab_ptr = use_lab
                        ? &crop_lab[lab_row_offset + static_cast<size_t>(col)]
                        : nullptr;
                    const uint8_t quantized_color = FindClosestPaletteColor(pixel, palette, effective_metric, lab_ptr);
                    ++color_histogram[quantized_color];
                }
            }
            bg_color = static_cast<uint8_t>(
                std::distance(color_histogram.begin(), std::max_element(color_histogram.begin(), color_histogram.end())));
        }

        // Identify the blank glyph slot (preferring 0x20 Space in C64 ROMs) so
        // blank/solid-background cells map cleanly to Space instead of '@'.
        const auto is_blank_rom_glyph = [&rom_charset](int glyph_index) noexcept -> bool {
            const size_t base = static_cast<size_t>(glyph_index) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                if (rom_charset[base + row] != 0U) {
                    return false;
                }
            }
            return true;
        };
        uint16_t blank_slot = 0x20U;
        bool has_blank_slot = is_blank_rom_glyph(0x20);
        if (!has_blank_slot) {
            for (int glyph = 0; glyph < 256; ++glyph) {
                if (is_blank_rom_glyph(glyph)) {
                    blank_slot = static_cast<uint16_t>(glyph);
                    has_blank_slot = true;
                    break;
                }
            }
        }
        const uint8_t default_blank_fg = (bg_color == 1U) ? uint8_t { 0U } : uint8_t { 1U };

        State::MapBuffer map_cells(static_cast<size_t>(map_width) * static_cast<size_t>(map_height), blank_slot);
        State::ColorMapBuffer color_cells(static_cast<size_t>(map_width) * static_cast<size_t>(map_height), default_blank_fg);

        // Pre-split all 256 ROM glyphs into 4-bit high/low row nibbles once per
        // image so per-cell matching evaluates each glyph in 16 L1 LUT lookups.
        std::array<std::array<uint8_t, 8>, 256> glyph_hi_nibbles { };
        std::array<std::array<uint8_t, 8>, 256> glyph_lo_nibbles { };
        for (size_t glyph = 0U; glyph < 256U; ++glyph) {
            const size_t base = glyph * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                const uint8_t bits = rom_charset[base + row];
                glyph_hi_nibbles[glyph][row] = static_cast<uint8_t>(bits >> 4U);
                glyph_lo_nibbles[glyph][row] = static_cast<uint8_t>(bits & 0x0FU);
            }
        }

        // Foreground-major error deltas relative to `bg_color`:
        // `delta_score(glyph, fg) = sum_{bit set at px} (fg_error[px][fg] - bg_error[px])`.
        // Combined with per-fg negative-delta lower-bound pruning and 4-bit row
        // nibble LUTs, this yields the exact optimal `(glyph, fg)` per cell.
        std::array<std::array<double, 64>, kColorCount> fg_pixel_deltas { };
        std::array<std::array<double, 16>, 8> hi_nibble_lut { };
        std::array<std::array<double, 16>, 8> lo_nibble_lut { };

        for (int crop_y = 0; crop_y < crop_height; ++crop_y) {
            const int src_char_y = crop_start_y + crop_y;
            const int dst_map_y = options.preserveFullCanvasMap ? src_char_y : crop_y;
            for (int crop_x = 0; crop_x < crop_width; ++crop_x) {
                const int src_char_x = crop_start_x + crop_x;
                const int dst_map_x = options.preserveFullCanvasMap ? src_char_x : crop_x;

                for (int local_y = 0; local_y < 8; ++local_y) {
                    const int src_y = (src_char_y * 8) + local_y;
                    const int crop_pixel_y = (crop_y * 8) + local_y;
                    const size_t src_row_base = (static_cast<size_t>(src_y) * static_cast<size_t>(grid_width))
                        + static_cast<size_t>(src_char_x * 8);
                    const size_t lab_row_base = (static_cast<size_t>(crop_pixel_y) * static_cast<size_t>(crop_pixel_width))
                        + static_cast<size_t>(crop_x * 8);
                    const size_t pixel_row_base = static_cast<size_t>(local_y * 8);
                    for (int local_x = 0; local_x < 8; ++local_x) {
                        const RgbPixel& src = sample_rgb[src_row_base + static_cast<size_t>(local_x)];
                        const LabColor* const lab_ptr = use_lab
                            ? &crop_lab[lab_row_base + static_cast<size_t>(local_x)]
                            : nullptr;
                        const double bg_error = ComputeColorDistance(
                            src, static_cast<int>(bg_color), palette, effective_metric, lab_ptr);
                        const size_t pixel_index = pixel_row_base + static_cast<size_t>(local_x);
                        for (int fg = 0; fg < kColorCount; ++fg) {
                            if (fg == static_cast<int>(bg_color)) {
                                continue;
                            }
                            fg_pixel_deltas[static_cast<size_t>(fg)][pixel_index] = ComputeColorDistance(
                                                                                        src, fg, palette, effective_metric, lab_ptr)
                                - bg_error;
                        }
                    }
                }

                double best_delta = has_blank_slot ? 0.0 : std::numeric_limits<double>::max();
                uint16_t best_glyph = blank_slot;
                uint8_t best_fg = default_blank_fg;

                for (int fg = 0; fg < kColorCount; ++fg) {
                    if (fg == static_cast<int>(bg_color)) {
                        continue;
                    }
                    const std::array<double, 64>& deltas = fg_pixel_deltas[static_cast<size_t>(fg)];

                    // Exact branch-and-bound lower bound: no glyph can beat the sum
                    // of all negative pixel deltas for this foreground color.
                    double min_possible_delta = 0.0;
                    for (size_t pixel_index = 0U; pixel_index < 64U; ++pixel_index) {
                        if (deltas[pixel_index] < 0.0) {
                            min_possible_delta += deltas[pixel_index];
                        }
                    }
                    if (min_possible_delta > best_delta + 1e-9) {
                        continue;
                    }
                    // Solid-background cells already achieve exact 0.0 delta with
                    // `blank_slot` (preferring 0x20 Space) and `default_blank_fg`,
                    // so skip LUT construction and glyph sweeps when this foreground
                    // color offers no negative pixel deltas.
                    if (has_blank_slot && best_delta == 0.0 && min_possible_delta == 0.0) {
                        continue;
                    }

                    // Build 4-bit row nibble LUTs for this foreground color.
                    for (size_t row = 0U; row < 8U; ++row) {
                        const size_t base = row * 8U;
                        const double h0 = deltas[base + 0U];
                        const double h1 = deltas[base + 1U];
                        const double h2 = deltas[base + 2U];
                        const double h3 = deltas[base + 3U];
                        std::array<double, 16>& hi_row = hi_nibble_lut[row];
                        hi_row[0] = 0.0;
                        hi_row[1] = h3;
                        hi_row[2] = h2;
                        hi_row[3] = h2 + h3;
                        hi_row[4] = h1;
                        hi_row[5] = h1 + h3;
                        hi_row[6] = h1 + h2;
                        hi_row[7] = h1 + h2 + h3;
                        hi_row[8] = h0;
                        hi_row[9] = h0 + h3;
                        hi_row[10] = h0 + h2;
                        hi_row[11] = h0 + h2 + h3;
                        hi_row[12] = h0 + h1;
                        hi_row[13] = h0 + h1 + h3;
                        hi_row[14] = h0 + h1 + h2;
                        hi_row[15] = h0 + h1 + h2 + h3;

                        const double l0 = deltas[base + 4U];
                        const double l1 = deltas[base + 5U];
                        const double l2 = deltas[base + 6U];
                        const double l3 = deltas[base + 7U];
                        std::array<double, 16>& lo_row = lo_nibble_lut[row];
                        lo_row[0] = 0.0;
                        lo_row[1] = l3;
                        lo_row[2] = l2;
                        lo_row[3] = l2 + l3;
                        lo_row[4] = l1;
                        lo_row[5] = l1 + l3;
                        lo_row[6] = l1 + l2;
                        lo_row[7] = l1 + l2 + l3;
                        lo_row[8] = l0;
                        lo_row[9] = l0 + l3;
                        lo_row[10] = l0 + l2;
                        lo_row[11] = l0 + l2 + l3;
                        lo_row[12] = l0 + l1;
                        lo_row[13] = l0 + l1 + l3;
                        lo_row[14] = l0 + l1 + l2;
                        lo_row[15] = l0 + l1 + l2 + l3;
                    }

                    for (size_t glyph = 0U; glyph < 256U; ++glyph) {
                        const std::array<uint8_t, 8>& g_hi = glyph_hi_nibbles[glyph];
                        const std::array<uint8_t, 8>& g_lo = glyph_lo_nibbles[glyph];
                        const double delta_sum = hi_nibble_lut[0][g_hi[0]] + lo_nibble_lut[0][g_lo[0]]
                            + hi_nibble_lut[1][g_hi[1]] + lo_nibble_lut[1][g_lo[1]]
                            + hi_nibble_lut[2][g_hi[2]] + lo_nibble_lut[2][g_lo[2]]
                            + hi_nibble_lut[3][g_hi[3]] + lo_nibble_lut[3][g_lo[3]]
                            + hi_nibble_lut[4][g_hi[4]] + lo_nibble_lut[4][g_lo[4]]
                            + hi_nibble_lut[5][g_hi[5]] + lo_nibble_lut[5][g_lo[5]]
                            + hi_nibble_lut[6][g_hi[6]] + lo_nibble_lut[6][g_lo[6]]
                            + hi_nibble_lut[7][g_hi[7]] + lo_nibble_lut[7][g_lo[7]];
                        if (delta_sum < best_delta
                            || (delta_sum == best_delta
                                && (static_cast<uint16_t>(glyph) < best_glyph
                                    || (static_cast<uint16_t>(glyph) == best_glyph
                                        && static_cast<uint8_t>(fg) < best_fg)))) {
                            best_delta = delta_sum;
                            best_glyph = static_cast<uint16_t>(glyph);
                            best_fg = static_cast<uint8_t>(fg);
                        }
                    }
                }

                const size_t cell_offset = (static_cast<size_t>(dst_map_y) * static_cast<size_t>(map_width))
                    + static_cast<size_t>(dst_map_x);
                map_cells[cell_offset] = best_glyph;
                color_cells[cell_offset] = best_fg;
            }
        }

        auto state = std::make_unique<State>();
        State::CharsetBuffer charset_buffer(rom_charset.begin(), rom_charset.end());
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        if (!state->assignImportedBuffers(
                charset_buffer,
                tile_colors,
                QSize(map_width, map_height),
                std::vector<State::MapBuffer> { std::move(map_cells) },
                std::vector<State::ColorMapBuffer> { std::move(color_cells) },
                tile_properties,
                std::vector<uint16_t> { },
                State::CHARACTER_MODE_HIRES)) {
            return Result<ImageConversionOutput>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to build PETSCII State"));
        }
        const uint8_t bg1_color = static_cast<uint8_t>(options.manualBgColors[1] & kColorNibbleMask);
        const uint8_t bg2_color = static_cast<uint8_t>(options.manualBgColors[2] & kColorNibbleMask);
        const uint8_t bg3_color = static_cast<uint8_t>(options.manualBgColors[3] & kColorNibbleMask);
        state->setPenColorDirect(State::PEN_BACKGROUND, bg_color);
        state->setPenColorDirect(State::PEN_MULTICOLOR1, bg1_color);
        state->setPenColorDirect(State::PEN_MULTICOLOR2, bg2_color);
        state->setPenColorDirect(State::PEN_BACKGROUND3, bg3_color);
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        if (!document_name.isEmpty()) {
            state->setLoadedFilenameDirect(document_name);
        }

        ImageConversionOutput output;
        output.state = std::move(state);
        output.stats.mapSizeChars = QSize(map_width, map_height);
        output.stats.mapSizeTiles = QSize(map_width, map_height);
        output.stats.uniqueCharsBeforeMerge = 256;
        output.stats.finalCharCount = 256;
        output.stats.charLimit = 256;
        output.stats.uniqueTilesBeforeMerge = 256;
        output.stats.finalTileCount = 256;
        output.stats.resolvedBgColors[0] = bg_color;
        output.stats.resolvedBgColors[1] = bg1_color;
        output.stats.resolvedBgColors[2] = bg2_color;
        output.stats.resolvedBgColors[3] = bg3_color;
        return Result<ImageConversionOutput>::ok(std::move(output));
    }

    if (options.colorMetric == ColorDistanceMetric::kPaletteCycle
        || options.colorMetric == ColorDistanceMetric::kNeighbor) {
        IndexedC64Image quantized;
        quantized.width = grid_width;
        quantized.height = grid_height;
        quantized.doubleWidePixels = is_multicolor_geometry;
        quantized.pixels.resize(sample_rgb.size());
        for (size_t pixel_index = 0U; pixel_index < sample_rgb.size(); ++pixel_index) {
            quantized.pixels[pixel_index] = FindClosestPaletteColor(
                sample_rgb[pixel_index], palette, ColorDistanceMetric::kPerceptualLab);
        }

        ImageConversionOptions indexed_options = options;
        indexed_options.scaleMode = ImageScaleMode::kOriginal;
        indexed_options.doubleWideSourcePixels = is_multicolor_geometry;
        return convertIndexedToState(quantized, indexed_options, document_name);
    }

    return ConvertSampleGridToState(
        sample_rgb,
        nullptr,
        geometry.chars_width,
        geometry.chars_height,
        sample_cell_width,
        options,
        document_name,
        palette);
}

Result<ImageConversionOutput> convertIndexedToState(
    const IndexedC64Image& indexed,
    const ImageConversionOptions& options,
    const QString& document_name)
{
    if (options.petsciiMode) {
        return Result<ImageConversionOutput>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("PETSCII mode is not supported by convertIndexedToState(); use convertImageToState()"));
    }
    if (indexed.width <= 0 || indexed.height <= 0) {
        return Result<ImageConversionOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image has non-positive dimensions"));
    }
    const int64_t expected_pixels = static_cast<int64_t>(indexed.width) * static_cast<int64_t>(indexed.height);
    if (static_cast<int64_t>(indexed.pixels.size()) != expected_pixels) {
        return Result<ImageConversionOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image buffer size does not match width * height"));
    }

    const bool is_multicolor_geometry = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool source_is_double_wide = indexed.doubleWidePixels || options.doubleWideSourcePixels;
    const int cell_pixel_width = source_is_double_wide ? 4 : 8;
    const int64_t chars_width_i64 = std::max<int64_t>(
        1,
        (static_cast<int64_t>(indexed.width) + static_cast<int64_t>(cell_pixel_width) - 1)
            / static_cast<int64_t>(cell_pixel_width));
    const int64_t chars_height_i64 = std::max<int64_t>(
        1,
        (static_cast<int64_t>(indexed.height) + 7) / 8);

    if (chars_width_i64 > static_cast<int64_t>(kMaxOutputCharsPerAxis)
        || chars_height_i64 > static_cast<int64_t>(kMaxOutputCharsPerAxis)
        || (chars_width_i64 * chars_height_i64) > static_cast<int64_t>(kMaxOutputTotalChars)) {
        return Result<ImageConversionOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image character grid (%1x%2) exceeds maximum bounds")
                .arg(chars_width_i64)
                .arg(chars_height_i64));
    }

    const int chars_width = static_cast<int>(chars_width_i64);
    const int chars_height = static_cast<int>(chars_height_i64);

    const PaletteInfo palette = BuildActivePaletteInfo();
    const int sample_cell_width = is_multicolor_geometry ? 4 : 8;
    const int grid_width = chars_width * sample_cell_width;
    const int grid_height = chars_height * 8;
    const uint8_t matte_color_index = static_cast<uint8_t>(options.alphaMatteColor & kColorNibbleMask);

    std::vector<uint8_t> sample_indices(static_cast<size_t>(grid_width * grid_height), matte_color_index);
    std::vector<RgbPixel> sample_rgb(static_cast<size_t>(grid_width * grid_height), palette.rgb[matte_color_index]);

    for (int row = 0; row < grid_height; ++row) {
        if (row >= indexed.height) {
            continue;
        }
        for (int col = 0; col < grid_width; ++col) {
            if (is_multicolor_geometry && cell_pixel_width == 8) {
                const int left_x = col * 2;
                const int right_x = (col * 2) + 1;
                const uint8_t left_color = (left_x < indexed.width)
                    ? static_cast<uint8_t>(indexed.pixels[static_cast<size_t>((row * indexed.width) + left_x)] & kColorNibbleMask)
                    : matte_color_index;
                const uint8_t right_color = (right_x < indexed.width)
                    ? static_cast<uint8_t>(indexed.pixels[static_cast<size_t>((row * indexed.width) + right_x)] & kColorNibbleMask)
                    : left_color;
                const RgbPixel& left_rgb = palette.rgb[left_color];
                const RgbPixel& right_rgb = palette.rgb[right_color];
                const RgbPixel averaged_rgb {
                    static_cast<uint8_t>((left_rgb.r + right_rgb.r + 1) / 2),
                    static_cast<uint8_t>((left_rgb.g + right_rgb.g + 1) / 2),
                    static_cast<uint8_t>((left_rgb.b + right_rgb.b + 1) / 2),
                };
                const size_t dst_index = static_cast<size_t>((row * grid_width) + col);
                sample_indices[dst_index] = (left_color == right_color)
                    ? left_color
                    : FindClosestPaletteColor(averaged_rgb, palette, options.colorMetric);
                sample_rgb[dst_index] = averaged_rgb;
            } else {
                const int src_x = (!is_multicolor_geometry && source_is_double_wide) ? (col / 2) : col;
                if (src_x < indexed.width) {
                    const uint8_t color_index = static_cast<uint8_t>(
                        indexed.pixels[static_cast<size_t>((row * indexed.width) + src_x)] & kColorNibbleMask);
                    const size_t dst_index = static_cast<size_t>((row * grid_width) + col);
                    sample_indices[dst_index] = color_index;
                    sample_rgb[dst_index] = palette.rgb[color_index];
                }
            }
        }
    }

    return ConvertSampleGridToState(
        sample_rgb,
        &sample_indices,
        chars_width,
        chars_height,
        sample_cell_width,
        options,
        document_name,
        palette);
}

} // namespace vchar64
