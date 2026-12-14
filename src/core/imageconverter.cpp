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

// Headless RGB/RGBA and Koala Painter image-to-charset/tilemap conversion engine.
//
// Implements Pass 0 (alpha-matte-before-scale, brightness/contrast/Rec. 709
// saturation/gamma), Pass 1 (shared $D021..$D024 register selection), Pass 2
// (joint WxH tile $D800 + ECM 0xC0 bank solver, Bitmap Hi-Res/Multicolor
// VmxHi:VmxLo + CmxLo solver, cell-aware dithering, and Koala heuristics),
// Pass 3 (exact glyph dedup and opt-in O(U^2) weighted pixel merge up to 4,096
// cells in Bitmap modes), and Pass 4 (TILE_LAYOUT_ARBITRARY WxH tile assembly,
// dedup, opt-in merge, overflow clamping, and atomic State::assignImportedBuffers).

#include "core/imageconverter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QColor>
#include <QFile>
#include <QRgb>

#include "core/budgetmerger.h"
#include "palette.h"

namespace {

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
constexpr unsigned int kMcColorMask = 0x07U;
constexpr unsigned int kMcBit3Flag = 0x08U;
constexpr unsigned int kEcmPhysMask = 0x3FU;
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
    std::array<std::array<double, kColorCount>, kColorCount> lab_dist_sq { };
};

struct TargetCanvasGeometry {
    int chars_w = 0;
    int chars_h = 0;
    int cell_px_w = 8;
    int pixel_w = 0;
    int pixel_h = 0;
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
    uint8_t fg = 1U;
    uint8_t screen_color = State::kDefaultScreenColor;
    std::vector<uint8_t> sub_banks;
    std::vector<State::CharGlyph> sub_glyphs;
    std::vector<uint16_t> sub_phys;
};

struct UniqueGlyphEntry {
    State::CharGlyph glyph { };
    int weight = 0;
    std::array<int, kColorCount> mc_fg_hist { };
    std::array<int, kColorCount> vmx_hi_hist { };
    std::array<int, kColorCount> vmx_lo_hist { };
    uint8_t rep_fg = 0U;
    uint8_t rep_screen_color = State::kDefaultScreenColor;
};

struct UniqueTileEntry {
    std::vector<uint16_t> row_chars;
    uint8_t gated_color = State::TILE_COLORS_DEFAULT;
    uint8_t gated_screen_color = State::kDefaultScreenColor;
    uint8_t visual_fg = 1U;
    uint8_t visual_screen_color = State::kDefaultScreenColor;
    int weight = 0;
};

struct SampleGrid {
    const std::vector<RgbPixel>& sample_rgb;
    const std::vector<uint8_t>* sample_indices = nullptr;
    int chars_w = 0;
    int chars_h = 0;
    int cell_px_w = 8;
    int grid_w = 0;
    QRect crop_rect;
    int origin_char_x = 0;
    int origin_char_y = 0;
    int map_w = 0;
    int map_h = 0;
    int tile_w = 1;
    int tile_h = 1;
    bool is_mc_geometry = false;
    bool is_text_mc = false;
    bool is_ecm = false;
    bool is_bitmap_hr = false;
    bool is_bitmap_mc = false;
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
        if (char_x < 0 || char_x >= chars_w || char_y < 0 || char_y >= chars_h) {
            return palette.rgb[static_cast<size_t>(alpha_matte_color & kColorNibbleMask)];
        }
        const int pixel_y = (char_y * 8) + local_y;
        const int pixel_x = (char_x * cell_px_w) + local_x;
        return sample_rgb[static_cast<size_t>((pixel_y * grid_w) + pixel_x)];
    }

    [[nodiscard]] uint8_t ReadColorIndex(int char_x, int char_y, int local_x, int local_y) const noexcept
    {
        if (sample_indices == nullptr || char_x < 0 || char_x >= chars_w || char_y < 0 || char_y >= chars_h) {
            return static_cast<uint8_t>(alpha_matte_color & kColorNibbleMask);
        }
        const int pixel_y = (char_y * 8) + local_y;
        const int pixel_x = (char_x * cell_px_w) + local_x;
        return (*sample_indices)[static_cast<size_t>((pixel_y * grid_w) + pixel_x)];
    }
};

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

[[nodiscard]] double SrgbChannelToLinear(uint8_t channel) noexcept
{
    return GetSrgbLinearLut()[static_cast<size_t>(channel)];
}

[[nodiscard]] double LabPivot(double value) noexcept
{
    if (value > 0.008856) {
        return std::cbrt(value);
    }
    return (7.787 * value) + (16.0 / 116.0);
}

[[nodiscard]] LabColor RgbToLab(uint8_t red, uint8_t green, uint8_t blue) noexcept
{
    const double r_lin = SrgbChannelToLinear(red);
    const double g_lin = SrgbChannelToLinear(green);
    const double b_lin = SrgbChannelToLinear(blue);

    const double x_val = (0.4124564 * r_lin) + (0.3575761 * g_lin) + (0.1804375 * b_lin);
    const double y_val = (0.2126729 * r_lin) + (0.7151522 * g_lin) + (0.0721750 * b_lin);
    const double z_val = (0.0193339 * r_lin) + (0.1191920 * g_lin) + (0.9503041 * b_lin);

    const double fx = LabPivot(x_val / 0.95047);
    const double fy = LabPivot(y_val / 1.00000);
    const double fz = LabPivot(z_val / 1.08883);

    return LabColor {
        (116.0 * fy) - 16.0,
        500.0 * (fx - fy),
        200.0 * (fy - fz),
    };
}

[[nodiscard]] double ComputeRec709Luma(uint8_t red, uint8_t green, uint8_t blue) noexcept
{
    return (0.2126 * static_cast<double>(red))
        + (0.7152 * static_cast<double>(green))
        + (0.0722 * static_cast<double>(blue));
}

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
            const LabColor& ca = info.lab[static_cast<size_t>(row)];
            const LabColor& cb = info.lab[static_cast<size_t>(col)];
            const double dl = ca.l - cb.l;
            const double da = ca.a - cb.a;
            const double db = ca.b - cb.b;
            info.lab_dist_sq[static_cast<size_t>(row)][static_cast<size_t>(col)] = (dl * dl) + (da * da) + (db * db);
        }
    }
    return info;
}

[[nodiscard]] double ComputeColorDistance(
    const RgbPixel& pixel,
    int palette_index,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric,
    const LabColor* cached_pixel_lab = nullptr) noexcept
{
    const size_t slot = static_cast<size_t>(static_cast<unsigned int>(palette_index) & kColorNibbleMask);
    const RgbPixel& ref = palette.rgb[slot];

    if (metric == vchar64::ColorDistanceMetric::kLuminance) {
        const double diff = ComputeRec709Luma(pixel.r, pixel.g, pixel.b) - palette.luma[slot];
        return diff * diff;
    }

    if (metric == vchar64::ColorDistanceMetric::kWeightedRgb) {
        const double dr = static_cast<double>(pixel.r) - static_cast<double>(ref.r);
        const double dg = static_cast<double>(pixel.g) - static_cast<double>(ref.g);
        const double db = static_cast<double>(pixel.b) - static_cast<double>(ref.b);
        const double r_mean = 0.5 * (static_cast<double>(pixel.r) + static_cast<double>(ref.r));
        return ((2.0 + (r_mean / 256.0)) * dr * dr)
            + (4.0 * dg * dg)
            + ((2.0 + ((255.0 - r_mean) / 256.0)) * db * db);
    }

    const LabColor px_lab = (cached_pixel_lab != nullptr)
        ? *cached_pixel_lab
        : RgbToLab(pixel.r, pixel.g, pixel.b);
    const LabColor& ref_lab = palette.lab[slot];
    const double dl = px_lab.l - ref_lab.l;
    const double da = px_lab.a - ref_lab.a;
    const double db = px_lab.b - ref_lab.b;
    return (dl * dl) + (da * da) + (db * db);
}

[[nodiscard]] uint8_t FindClosestPaletteColor(
    const RgbPixel& pixel,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric) noexcept
{
    const vchar64::ColorDistanceMetric effective_metric = (metric == vchar64::ColorDistanceMetric::kPaletteCycle
                                                              || metric == vchar64::ColorDistanceMetric::kNeighbor)
        ? vchar64::ColorDistanceMetric::kPerceptualLab
        : metric;

    LabColor px_lab { };
    const LabColor* lab_ptr = nullptr;
    if (effective_metric == vchar64::ColorDistanceMetric::kPerceptualLab) {
        px_lab = RgbToLab(pixel.r, pixel.g, pixel.b);
        lab_ptr = &px_lab;
    }

    int best_index = 0;
    double best_dist = std::numeric_limits<double>::max();
    for (int color_index = 0; color_index < kColorCount; ++color_index) {
        const double dist = ComputeColorDistance(pixel, color_index, palette, effective_metric, lab_ptr);
        if (dist < best_dist) {
            best_dist = dist;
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

    const bool is_mc_geometry = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const int cell_px_w = (is_mc_geometry && options.doubleWideSourcePixels) ? 4 : 8;
    constexpr int kCellPxH = 8;

    int chars_w = 0;
    int chars_h = 0;
    switch (options.scaleMode) {
    case vchar64::ImageScaleMode::kOriginal:
        chars_w = std::max(1, (source_size.width() + cell_px_w - 1) / cell_px_w);
        chars_h = std::max(1, (source_size.height() + kCellPxH - 1) / kCellPxH);
        break;
    case vchar64::ImageScaleMode::kFitC64Screen:
        chars_w = 40;
        chars_h = 25;
        break;
    case vchar64::ImageScaleMode::kCustomChars:
        if (options.customCharSize.width() <= 0 || options.customCharSize.height() <= 0) {
            return vchar64::Result<TargetCanvasGeometry>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Custom character dimensions must be positive"));
        }
        chars_w = options.customCharSize.width();
        chars_h = options.customCharSize.height();
        break;
    }

    const int64_t total_chars = static_cast<int64_t>(chars_w) * static_cast<int64_t>(chars_h);
    if (chars_w > vchar64::kMaxOutputCharsPerAxis
        || chars_h > vchar64::kMaxOutputCharsPerAxis
        || total_chars > static_cast<int64_t>(vchar64::kMaxOutputTotalChars)) {
        return vchar64::Result<TargetCanvasGeometry>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Target canvas (%1x%2 chars) exceeds maximum bounds (%3 chars/axis, %4 total)")
                .arg(chars_w)
                .arg(chars_h)
                .arg(vchar64::kMaxOutputCharsPerAxis)
                .arg(vchar64::kMaxOutputTotalChars));
    }

    TargetCanvasGeometry geometry;
    geometry.chars_w = chars_w;
    geometry.chars_h = chars_h;
    geometry.cell_px_w = cell_px_w;
    geometry.pixel_w = chars_w * cell_px_w;
    geometry.pixel_h = chars_h * kCellPxH;
    return vchar64::Result<TargetCanvasGeometry>::ok(geometry);
}

// Applies gamma, contrast, brightness, and Rec. 709 saturation in normalized [0, 1] RGB space.
[[nodiscard]] QRgb AdjustPixelRgb(
    QRgb pixel,
    double brightness_norm,
    double contrast_factor,
    double sat_factor,
    double gamma_val) noexcept
{
    double r_val = static_cast<double>(qRed(pixel)) / 255.0;
    double g_val = static_cast<double>(qGreen(pixel)) / 255.0;
    double b_val = static_cast<double>(qBlue(pixel)) / 255.0;

    if (std::abs(gamma_val - 1.0) > 1e-6) {
        r_val = std::pow(r_val, gamma_val);
        g_val = std::pow(g_val, gamma_val);
        b_val = std::pow(b_val, gamma_val);
    }

    r_val = ((r_val - 0.5) * contrast_factor) + 0.5 + brightness_norm;
    g_val = ((g_val - 0.5) * contrast_factor) + 0.5 + brightness_norm;
    b_val = ((b_val - 0.5) * contrast_factor) + 0.5 + brightness_norm;

    r_val = std::clamp(r_val, 0.0, 1.0);
    g_val = std::clamp(g_val, 0.0, 1.0);
    b_val = std::clamp(b_val, 0.0, 1.0);

    if (std::abs(sat_factor - 1.0) > 1e-6) {
        const double luma = (0.2126 * r_val) + (0.7152 * g_val) + (0.0722 * b_val);
        r_val = std::clamp(luma + ((r_val - luma) * sat_factor), 0.0, 1.0);
        g_val = std::clamp(luma + ((g_val - luma) * sat_factor), 0.0, 1.0);
        b_val = std::clamp(luma + ((b_val - luma) * sat_factor), 0.0, 1.0);
    }

    const int out_r = std::clamp(static_cast<int>(std::lround(r_val * 255.0)), 0, 255);
    const int out_g = std::clamp(static_cast<int>(std::lround(g_val * 255.0)), 0, 255);
    const int out_b = std::clamp(static_cast<int>(std::lround(b_val * 255.0)), 0, 255);
    return qRgb(out_r, out_g, out_b);
}

// Composites alpha over `alphaMatteColor` BEFORE scaling so smooth interpolation
// never bleeds hidden transparent RGB channels (black/magenta halo) into edges.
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

    const vchar64::Result<TargetCanvasGeometry> geom_res = ComputeTargetCharCanvas(source.size(), options);
    if (!geom_res.isOk()) {
        return vchar64::Result<QImage>::err(geom_res.error().code, geom_res.error().detail);
    }
    out_geometry = geom_res.value();

    const bool source_has_alpha = source.hasAlphaChannel();
    const QImage argb = (source.format() == QImage::Format_ARGB32)
        ? source
        : source.convertToFormat(QImage::Format_ARGB32);
    if (argb.isNull()) {
        return vchar64::Result<QImage>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to normalize source image to ARGB32"));
    }

    const QColor matte_color = Palette::getColor(static_cast<int>(options.alphaMatteColor & kColorNibbleMask));
    const QRgb matte_rgb = matte_color.rgba();

    QImage composited;
    if (!source_has_alpha) {
        composited = argb;
    } else {
        const int matte_r = matte_color.red();
        const int matte_g = matte_color.green();
        const int matte_b = matte_color.blue();
        composited = QImage(argb.size(), QImage::Format_ARGB32);
        if (composited.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to allocate composited image buffer"));
        }

        for (int row = 0; row < argb.height(); ++row) {
            const QRgb* const src_line = static_cast<const QRgb*>(static_cast<const void*>(argb.constScanLine(row)));
            QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(composited.scanLine(row)));
            for (int col = 0; col < argb.width(); ++col) {
                const QRgb px = src_line[col];
                const int alpha = qAlpha(px);
                if (alpha == 255) {
                    dst_line[col] = qRgb(qRed(px), qGreen(px), qBlue(px));
                } else if (alpha == 0) {
                    dst_line[col] = matte_rgb;
                } else {
                    const int inv = 255 - alpha;
                    const int blended_r = ((qRed(px) * alpha) + (matte_r * inv) + 127) / 255;
                    const int blended_g = ((qGreen(px) * alpha) + (matte_g * inv) + 127) / 255;
                    const int blended_b = ((qBlue(px) * alpha) + (matte_b * inv) + 127) / 255;
                    dst_line[col] = qRgb(blended_r, blended_g, blended_b);
                }
            }
        }
    }

    QImage canvas;
    if (options.scaleMode == vchar64::ImageScaleMode::kOriginal) {
        canvas = QImage(out_geometry.pixel_w, out_geometry.pixel_h, QImage::Format_ARGB32);
        if (canvas.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to allocate target canvas buffer"));
        }
        canvas.fill(matte_rgb);
        const int copy_w = std::min(composited.width(), canvas.width());
        const int copy_h = std::min(composited.height(), canvas.height());
        for (int row = 0; row < copy_h; ++row) {
            const QRgb* const src_line = static_cast<const QRgb*>(static_cast<const void*>(composited.constScanLine(row)));
            QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(canvas.scanLine(row)));
            std::copy_n(src_line, static_cast<size_t>(copy_w), dst_line);
        }
    } else {
        const Qt::TransformationMode mode = options.smoothScaling
            ? Qt::SmoothTransformation
            : Qt::FastTransformation;
        canvas = composited.scaled(out_geometry.pixel_w, out_geometry.pixel_h, Qt::IgnoreAspectRatio, mode);
        if (canvas.format() != QImage::Format_ARGB32) {
            canvas = canvas.convertToFormat(QImage::Format_ARGB32);
        }
        if (canvas.isNull()) {
            return vchar64::Result<QImage>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to scale source image to target canvas"));
        }
    }

    const int adj_brightness = std::clamp(options.adjustments.brightness, -100, 100);
    const int adj_contrast = std::clamp(options.adjustments.contrast, -100, 100);
    const int adj_saturation = std::clamp(options.adjustments.saturation, -100, 100);
    const double adj_gamma = std::clamp(options.adjustments.gamma, 0.20, 3.00);

    const bool has_adjustments = (adj_brightness != 0)
        || (adj_contrast != 0)
        || (adj_saturation != 0)
        || (std::abs(adj_gamma - 1.0) > 1e-6);

    if (has_adjustments) {
        const double brightness_norm = static_cast<double>(adj_brightness) / 100.0;
        const double c255 = static_cast<double>(adj_contrast) * 2.55;
        const double contrast_factor = (259.0 * (c255 + 255.0)) / (255.0 * (259.0 - std::min(c255, 258.0)));
        const double sat_factor = 1.0 + (static_cast<double>(adj_saturation) / 100.0);

        for (int row = 0; row < canvas.height(); ++row) {
            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(canvas.scanLine(row)));
            for (int col = 0; col < canvas.width(); ++col) {
                line[col] = AdjustPixelRgb(line[col], brightness_norm, contrast_factor, sat_factor, adj_gamma);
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
                for (int local_x = 0; local_x < grid.cell_px_w; ++local_x) {
                    const uint8_t color_index = (grid.sample_indices != nullptr)
                        ? grid.ReadColorIndex(char_x, char_y, local_x, local_y)
                        : FindClosestPaletteColor(grid.ReadRgb(char_x, char_y, local_x, local_y), grid.palette, metric);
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
// proximity heuristics and records the displaced high color in `out_hi_color` (-1 if none).
[[nodiscard]] int FindKoalaCellColorRam(
    const std::array<int, 32>& cell_colors,
    const std::array<uint8_t, 3>& d02x,
    bool prefer_low_fg,
    vchar64::ColorDistanceMetric metric,
    int& out_hi_color)
{
    out_hi_color = -1;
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

    const auto is_d02x = [&](int color) {
        return color == static_cast<int>(d02x[0])
            || color == static_cast<int>(d02x[1])
            || color == static_cast<int>(d02x[2]);
    };

    int cached_color = -1;
    int cached_hi_color = -1;
    for (const std::pair<int, int>& entry : used_colors) {
        if (entry.first <= 0 || is_d02x(entry.second)) {
            continue;
        }
        if (entry.second < 8) {
            return entry.second;
        }
        if (!prefer_low_fg || cached_color == -1) {
            std::vector<int> candidates;
            candidates.reserve(8U);
            for (int low = 0; low < 8; ++low) {
                if (!is_d02x(low)) {
                    candidates.push_back(low);
                }
            }
            cached_color = (metric == vchar64::ColorDistanceMetric::kLuminance)
                ? GetColorByLuminanceProximity(entry.second, candidates)
                : GetColorByPaletteProximity(entry.second, candidates);
            cached_hi_color = entry.second;
            if (!prefer_low_fg) {
                out_hi_color = cached_hi_color;
                return cached_color;
            }
        }
    }

    if (cached_color != -1) {
        out_hi_color = cached_hi_color;
        return cached_color;
    }
    return 0;
}

// Quantizes a 4x8 Koala cell into 2bpp multicolor bytes using optional 11-mask
// neighbor error propagation followed by a legal-color proximity fallback.
void QuantizeKoalaCell(
    const std::array<int, 32>& cell_colors,
    const std::array<uint8_t, 3>& d02x,
    int fg_low,
    int hi_color_ram,
    vchar64::ColorDistanceMetric metric,
    const PaletteInfo& palette,
    State::CharGlyph& out_glyph)
{
    std::array<int, 32> working = cell_colors;
    const auto is_legal = [&](int color) {
        return color == fg_low
            || color == static_cast<int>(d02x[0])
            || color == static_cast<int>(d02x[1])
            || color == static_cast<int>(d02x[2]);
    };

    const std::vector<int> legal_colors = {
        static_cast<int>(d02x[0]),
        static_cast<int>(d02x[1]),
        static_cast<int>(d02x[2]),
        fg_low,
    };

    if (metric == vchar64::ColorDistanceMetric::kNeighbor) {
        for (const uint8_t mask : kNeighborMasks) {
            bool changed = false;
            do {
                changed = false;
                for (int py = 0; py < 8; ++py) {
                    for (int px = 0; px < 4; ++px) {
                        const size_t pos = static_cast<size_t>((py * 4) + px);
                        const int current = working[pos];
                        if (is_legal(current)) {
                            continue;
                        }
                        if (hi_color_ram != -1 && current == hi_color_ram) {
                            working[pos] = fg_low;
                            changed = true;
                            continue;
                        }

                        std::vector<std::pair<int, int>> neighbor_counts;
                        neighbor_counts.reserve(kColorCount);
                        for (int color = 0; color < kColorCount; ++color) {
                            neighbor_counts.emplace_back(0, color);
                        }
                        for (size_t dir = 0U; dir < kNeighborOffsets.size(); ++dir) {
                            if ((mask & static_cast<uint8_t>(1U << dir)) == 0U) {
                                continue;
                            }
                            const int nx = px + kNeighborOffsets[dir][0];
                            const int ny = py + kNeighborOffsets[dir][1];
                            if (nx < 0 || nx >= 4 || ny < 0 || ny >= 8) {
                                continue;
                            }
                            const int neighbor_color = working[static_cast<size_t>((ny * 4) + nx)];
                            if (neighbor_color >= 0 && neighbor_color < kColorCount) {
                                neighbor_counts[static_cast<size_t>(neighbor_color)].first++;
                            }
                        }
                        std::sort(neighbor_counts.begin(), neighbor_counts.end());
                        const int best_neighbor = neighbor_counts.back().second;
                        if (neighbor_counts.back().first > 0 && is_legal(best_neighbor)) {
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
            double best_dist = std::numeric_limits<double>::max();
            for (const int candidate : legal_colors) {
                const double dist = palette.lab_dist_sq[static_cast<size_t>(pixel_color)]
                                                       [static_cast<size_t>(candidate)];
                if (dist < best_dist) {
                    best_dist = dist;
                    best_legal = candidate;
                }
            }
            pixel_color = best_legal;
        }
    }

    for (int py = 0; py < 8; ++py) {
        uint8_t byte_val = 0U;
        for (int px = 0; px < 4; ++px) {
            const int color = working[static_cast<size_t>((py * 4) + px)];
            unsigned int pen = 0U;
            if (color == static_cast<int>(d02x[0])) {
                pen = 0U;
            } else if (color == static_cast<int>(d02x[1])) {
                pen = 1U;
            } else if (color == static_cast<int>(d02x[2])) {
                pen = 2U;
            } else {
                pen = 3U;
            }
            const unsigned int shift = static_cast<unsigned int>(6 - (px * 2));
            byte_val = static_cast<uint8_t>(byte_val | static_cast<uint8_t>(pen << shift));
        }
        out_glyph[static_cast<size_t>(py)] = byte_val;
    }
}

[[nodiscard]] uint8_t PackScreenColor(uint8_t vmx_hi, uint8_t vmx_lo) noexcept
{
    return static_cast<uint8_t>(
        ((static_cast<unsigned int>(vmx_hi) & kColorNibbleMask) << 4U)
        | (static_cast<unsigned int>(vmx_lo) & kColorNibbleMask));
}

// Computes distances from `px` to all 16 C64 palette entries while converting `px`
// to CIELAB at most once when `use_lab` is true.
[[nodiscard]] std::array<double, kColorCount> ComputePixelPaletteDistances(
    const RgbPixel& px,
    const PaletteInfo& palette,
    vchar64::ColorDistanceMetric metric,
    bool use_lab) noexcept
{
    LabColor px_lab { };
    const LabColor* lab_ptr = nullptr;
    if (use_lab) {
        px_lab = RgbToLab(px.r, px.g, px.b);
        lab_ptr = &px_lab;
    }
    std::array<double, kColorCount> row { };
    for (int color = 0; color < kColorCount; ++color) {
        row[static_cast<size_t>(color)] = ComputeColorDistance(px, color, palette, metric, lab_ptr);
    }
    return row;
}

// Populates `out_dists[0..pixel_count - 1]` with per-pixel palette distances for a single
// `cell_px_w x 8` cell (32 pixels in Multicolor geometry, 64 in Hi-Res/ECM), returning pixel_count.
[[nodiscard]] int FillCellPixelDistances(
    const SampleGrid& grid,
    int char_x,
    int char_y,
    std::array<std::array<double, kColorCount>, 64>& out_dists) noexcept
{
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
    int pixel_count = 0;
    for (int local_y = 0; local_y < 8; ++local_y) {
        for (int local_x = 0; local_x < grid.cell_px_w; ++local_x) {
            const RgbPixel px = grid.ReadRgb(char_x, char_y, local_x, local_y);
            out_dists[static_cast<size_t>(pixel_count++)] = ComputePixelPaletteDistances(
                px, grid.palette, grid.rgb_metric, use_lab);
        }
    }
    return pixel_count;
}

// Evaluates all 4 ECM background banks ($D021..$D024) for a single cell using precomputed
// per-pixel palette distances and returns the bank index (0..3) with lowest total error.
[[nodiscard]] EcmBankChoice SolveCellEcmBankFromDists(
    const std::array<std::array<double, kColorCount>, 64>& cell_dists,
    int pixel_count,
    const std::array<uint8_t, 4>& resolved_bg,
    int candidate_fg) noexcept
{
    const size_t fg_slot = static_cast<size_t>(static_cast<unsigned int>(candidate_fg) & kColorNibbleMask);
    EcmBankChoice best;
    best.error = std::numeric_limits<double>::max();
    for (int bank = 0; bank < 4; ++bank) {
        double bank_err = 0.0;
        const size_t bg_slot = static_cast<size_t>(resolved_bg[static_cast<size_t>(bank)] & kColorNibbleMask);
        for (int i = 0; i < pixel_count; ++i) {
            const std::array<double, kColorCount>& row = cell_dists[static_cast<size_t>(i)];
            bank_err += std::min(row[bg_slot], row[fg_slot]);
        }
        if (bank_err < best.error) {
            best.error = bank_err;
            best.bank = bank;
        }
    }
    return best;
}

// Computes total quantization error for one cell under `candidate_fg` from precomputed
// per-pixel distances (avoiding redundant CIELAB conversions across candidate colors).
[[nodiscard]] double ComputeCellErrorForFgFromDists(
    const std::array<std::array<double, kColorCount>, 64>& cell_dists,
    int pixel_count,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    int candidate_fg) noexcept
{
    if (grid.is_ecm) {
        return SolveCellEcmBankFromDists(cell_dists, pixel_count, resolved_bg, candidate_fg).error;
    }

    const size_t fg_slot = static_cast<size_t>(static_cast<unsigned int>(candidate_fg) & kColorNibbleMask);
    const size_t bg0_slot = static_cast<size_t>(resolved_bg[0] & kColorNibbleMask);
    double err = 0.0;
    if (grid.is_mc_geometry) {
        const size_t bg1_slot = static_cast<size_t>(resolved_bg[1] & kColorNibbleMask);
        const size_t bg2_slot = static_cast<size_t>(resolved_bg[2] & kColorNibbleMask);
        for (int i = 0; i < pixel_count; ++i) {
            const std::array<double, kColorCount>& row = cell_dists[static_cast<size_t>(i)];
            err += std::min({ row[bg0_slot], row[bg1_slot], row[bg2_slot], row[fg_slot] });
        }
        return err;
    }

    for (int i = 0; i < pixel_count; ++i) {
        const std::array<double, kColorCount>& row = cell_dists[static_cast<size_t>(i)];
        err += std::min(row[bg0_slot], row[fg_slot]);
    }
    return err;
}

// Precomputes per-pixel distances to all 16 C64 palette colors across `grid.crop_rect`.
[[nodiscard]] std::vector<std::array<double, kColorCount>> BuildCropPixelDistances(
    const SampleGrid& grid)
{
    const int64_t crop_pixels = static_cast<int64_t>(grid.crop_rect.width())
        * static_cast<int64_t>(grid.crop_rect.height())
        * static_cast<int64_t>(grid.cell_px_w) * 8LL;
    std::vector<std::array<double, kColorCount>> dists;
    dists.reserve(static_cast<size_t>(std::max<int64_t>(0LL, crop_pixels)));
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
    const int crop_end_y = grid.crop_rect.y() + grid.crop_rect.height();
    const int crop_end_x = grid.crop_rect.x() + grid.crop_rect.width();
    for (int char_y = grid.crop_rect.y(); char_y < crop_end_y; ++char_y) {
        for (int char_x = grid.crop_rect.x(); char_x < crop_end_x; ++char_x) {
            for (int local_y = 0; local_y < 8; ++local_y) {
                for (int local_x = 0; local_x < grid.cell_px_w; ++local_x) {
                    const RgbPixel px = grid.ReadRgb(char_x, char_y, local_x, local_y);
                    dists.push_back(ComputePixelPaletteDistances(px, grid.palette, grid.rgb_metric, use_lab));
                }
            }
        }
    }
    return dists;
}

// Precomputes per-pixel distances to all 16 C64 palette colors for the active cells
// of a WxH tile placement (at most 8*8*64 = 4,096 pixels).
[[nodiscard]] std::vector<std::array<double, kColorCount>> BuildPlacementPixelDistances(
    const SampleGrid& grid,
    int base_cx,
    int base_cy)
{
    std::vector<std::array<double, kColorCount>> dists;
    dists.reserve(static_cast<size_t>(grid.tile_w * grid.tile_h * grid.cell_px_w * 8));
    const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);

    for (int sub_y = 0; sub_y < grid.tile_h; ++sub_y) {
        for (int sub_x = 0; sub_x < grid.tile_w; ++sub_x) {
            const int char_x = base_cx + sub_x;
            const int char_y = base_cy + sub_y;
            if (!grid.IsCellInsideCrop(char_x, char_y)) {
                continue;
            }
            for (int local_y = 0; local_y < 8; ++local_y) {
                for (int local_x = 0; local_x < grid.cell_px_w; ++local_x) {
                    const RgbPixel px = grid.ReadRgb(char_x, char_y, local_x, local_y);
                    dists.push_back(ComputePixelPaletteDistances(px, grid.palette, grid.rgb_metric, use_lab));
                }
            }
        }
    }
    return dists;
}

// Evaluates all C(16, 2) = 120 canonical pairs (VmxLo < VmxHi) over a precomputed
// pixel distance matrix and returns the exact lowest-error Bitmap Hi-Res pair.
[[nodiscard]] BitmapHiResPair SolveBitmapHiResPairFromDists(
    const std::vector<std::array<double, kColorCount>>& dists) noexcept
{
    if (dists.empty()) {
        return BitmapHiResPair { 0U, 1U };
    }
    double best_err = std::numeric_limits<double>::max();
    uint8_t best_lo = 0U;
    uint8_t best_hi = 1U;
    for (int c0 = 0; c0 < kColorCount; ++c0) {
        for (int c1 = c0 + 1; c1 < kColorCount; ++c1) {
            double err = 0.0;
            for (const std::array<double, kColorCount>& row : dists) {
                err += std::min(row[static_cast<size_t>(c0)], row[static_cast<size_t>(c1)]);
            }
            if (err < best_err) {
                best_err = err;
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
        * static_cast<int64_t>(grid.cell_px_w) * 8LL;
    if (crop_pixels <= 4096LL) {
        return SolveBitmapHiResPairFromDists(BuildCropPixelDistances(grid));
    }

    std::array<std::array<double, kColorCount>, kColorCount> color_dist { };
    for (int src_color = 0; src_color < kColorCount; ++src_color) {
        const RgbPixel& src_rgb = grid.palette.rgb[static_cast<size_t>(src_color)];
        for (int dst_color = 0; dst_color < kColorCount; ++dst_color) {
            color_dist[static_cast<size_t>(src_color)][static_cast<size_t>(dst_color)] = ComputeColorDistance(
                src_rgb, dst_color, grid.palette, grid.rgb_metric, &grid.palette.lab[static_cast<size_t>(src_color)]);
        }
    }

    double best_err = std::numeric_limits<double>::max();
    uint8_t best_lo = 0U;
    uint8_t best_hi = 1U;
    for (int c0 = 0; c0 < kColorCount; ++c0) {
        for (int c1 = c0 + 1; c1 < kColorCount; ++c1) {
            double err = 0.0;
            for (int src_color = 0; src_color < kColorCount; ++src_color) {
                const int weight = crop_histogram[static_cast<size_t>(src_color)];
                if (weight <= 0) {
                    continue;
                }
                const double d0 = color_dist[static_cast<size_t>(src_color)][static_cast<size_t>(c0)];
                const double d1 = color_dist[static_cast<size_t>(src_color)][static_cast<size_t>(c1)];
                err += static_cast<double>(weight) * std::min(d0, d1);
            }
            if (err < best_err) {
                best_err = err;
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
    const std::vector<std::array<double, kColorCount>>& dists,
    uint8_t bg0)
{
    const uint8_t bg_color = static_cast<uint8_t>(bg0 & kColorNibbleMask);
    const size_t bg_slot = static_cast<size_t>(bg_color);
    if (dists.empty()) {
        return BitmapMulticolorTriplet { bg_color, bg_color, bg_color };
    }
    const size_t pixel_count = dists.size();

    std::vector<double> cur_min(pixel_count, 0.0);
    double cur_total_err = 0.0;
    for (size_t i = 0U; i < pixel_count; ++i) {
        cur_min[i] = dists[i][bg_slot];
        cur_total_err += cur_min[i];
    }

    std::array<uint8_t, 3> triplet { bg_color, bg_color, bg_color };
    for (size_t slot = 0U; slot < 3U; ++slot) {
        int best_color = static_cast<int>(bg_color);
        double best_err = cur_total_err;
        for (int candidate = 0; candidate < kColorCount; ++candidate) {
            double err = 0.0;
            const size_t cand_slot = static_cast<size_t>(candidate);
            for (size_t i = 0U; i < pixel_count; ++i) {
                err += std::min(cur_min[i], dists[i][cand_slot]);
            }
            if (err < (best_err - 1e-9)) {
                best_err = err;
                best_color = candidate;
            }
        }
        triplet[slot] = static_cast<uint8_t>(best_color);
        const size_t chosen_slot = static_cast<size_t>(best_color);
        cur_total_err = 0.0;
        for (size_t i = 0U; i < pixel_count; ++i) {
            cur_min[i] = std::min(cur_min[i], dists[i][chosen_slot]);
            cur_total_err += cur_min[i];
        }
    }

    // 1-pass coordinate refinement: re-optimize each color holding $D021 and the other two fixed.
    std::vector<double> base_min(pixel_count, 0.0);
    for (size_t slot = 0U; slot < 3U; ++slot) {
        const size_t other_a = static_cast<size_t>(triplet[(slot + 1U) % 3U]);
        const size_t other_b = static_cast<size_t>(triplet[(slot + 2U) % 3U]);
        double base_total_err = 0.0;
        for (size_t i = 0U; i < pixel_count; ++i) {
            base_min[i] = std::min({ dists[i][bg_slot], dists[i][other_a], dists[i][other_b] });
            base_total_err += base_min[i];
        }
        int best_color = static_cast<int>(bg_color);
        double best_err = base_total_err;
        for (int candidate = 0; candidate < kColorCount; ++candidate) {
            double err = 0.0;
            const size_t cand_slot = static_cast<size_t>(candidate);
            for (size_t i = 0U; i < pixel_count; ++i) {
                err += std::min(base_min[i], dists[i][cand_slot]);
            }
            if (err < (best_err - 1e-9)) {
                best_err = err;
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
        * static_cast<int64_t>(grid.cell_px_w) * 8LL;
    if (crop_pixels <= 4096LL) {
        return SolveBitmapMulticolorTripletFromDists(BuildCropPixelDistances(grid), bg0);
    }

    // Weighted histogram formulation for large global canvases.
    std::vector<std::array<double, kColorCount>> weighted_dists;
    weighted_dists.reserve(kColorCount);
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
        weighted_dists.push_back(row);
    }
    return SolveBitmapMulticolorTripletFromDists(weighted_dists, bg0);
}

// Finds the global foreground color minimizing total quantization error across all
// cropped cells, respecting VIC-II's 0..7 limit in Text Multicolor mode.
// Computes per-cell palette distances once per cell so CIELAB conversion is never
// repeated across the 8..16 candidate foregrounds or 4 ECM banks.
[[nodiscard]] uint8_t SolveGlobalForeground(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg) noexcept
{
    const int max_fg = grid.is_text_mc ? 8 : kColorCount;
    const int crop_end_y = grid.crop_rect.y() + grid.crop_rect.height();
    const int crop_end_x = grid.crop_rect.x() + grid.crop_rect.width();

    std::array<double, kColorCount> total_errs { };
    std::array<std::array<double, kColorCount>, 64> cell_dists { };
    for (int char_y = grid.crop_rect.y(); char_y < crop_end_y; ++char_y) {
        for (int char_x = grid.crop_rect.x(); char_x < crop_end_x; ++char_x) {
            const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_dists);
            for (int candidate_fg = 0; candidate_fg < max_fg; ++candidate_fg) {
                total_errs[static_cast<size_t>(candidate_fg)] += ComputeCellErrorForFgFromDists(
                    cell_dists, pixel_count, grid, resolved_bg, candidate_fg);
            }
        }
    }

    double best_err = std::numeric_limits<double>::max();
    int best_fg = grid.is_text_mc ? 0 : 1;
    for (int candidate_fg = 0; candidate_fg < max_fg; ++candidate_fg) {
        const double total_err = total_errs[static_cast<size_t>(candidate_fg)];
        if (total_err < best_err) {
            best_err = total_err;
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
    std::vector<int>& koala_hi_colors)
{
    const int tile_area = grid.tile_w * grid.tile_h;
    const int max_fg = grid.is_text_mc ? 8 : kColorCount;
    const uint8_t inactive_screen_color = grid.is_bitmap_hr
        ? PackScreenColor(grid.alpha_matte_color, grid.alpha_matte_color)
        : State::kDefaultScreenColor;

    for (int tile_y = 0; tile_y < grid.map_h; ++tile_y) {
        for (int tile_x = 0; tile_x < grid.map_w; ++tile_x) {
            const size_t place_index = static_cast<size_t>((tile_y * grid.map_w) + tile_x);
            SolvedPlacement& place = placements[place_index];
            if (!place.active) {
                place.fg = solved_global_fg;
                place.screen_color = inactive_screen_color;
                continue;
            }

            const int base_cx = grid.origin_char_x + (tile_x * grid.tile_w);
            const int base_cy = grid.origin_char_y + (tile_y * grid.tile_h);

            if (grid.is_bitmap_hr) {
                if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                    place.screen_color = solved_global_screen_color;
                } else {
                    const std::vector<std::array<double, kColorCount>> dists = BuildPlacementPixelDistances(grid, base_cx, base_cy);
                    const BitmapHiResPair pair = SolveBitmapHiResPairFromDists(dists);
                    place.screen_color = PackScreenColor(pair.vmx_hi, pair.vmx_lo);
                }
                place.fg = solved_global_fg;
                continue;
            }

            if (grid.is_bitmap_mc) {
                if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                    place.screen_color = solved_global_screen_color;
                    place.fg = solved_global_fg;
                } else {
                    const std::vector<std::array<double, kColorCount>> dists = BuildPlacementPixelDistances(grid, base_cx, base_cy);
                    const BitmapMulticolorTriplet triplet = SolveBitmapMulticolorTripletFromDists(dists, resolved_bg[0]);
                    place.screen_color = PackScreenColor(triplet.vmx_hi, triplet.vmx_lo);
                    place.fg = triplet.cmx_lo;
                }
                continue;
            }

            if (use_koala_cell_path && grid.IsCellInsideCrop(base_cx, base_cy)) {
                std::array<int, 32> cell_colors { };
                for (int local_y = 0; local_y < 8; ++local_y) {
                    for (int local_x = 0; local_x < 4; ++local_x) {
                        cell_colors[static_cast<size_t>((local_y * 4) + local_x)] = static_cast<int>(grid.ReadColorIndex(base_cx, base_cy, local_x, local_y));
                    }
                }
                const std::array<uint8_t, 3> d02x = { resolved_bg[0], resolved_bg[1], resolved_bg[2] };
                int hi_color = -1;
                const int fg_low = FindKoalaCellColorRam(
                    cell_colors,
                    d02x,
                    options.preferLowForeground,
                    options.colorMetric,
                    hi_color);
                place.fg = static_cast<uint8_t>(fg_low & 0x07);
                koala_hi_colors[place_index] = hi_color;
                continue;
            }

            if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
                place.fg = solved_global_fg;
                if (grid.is_ecm) {
                    std::array<std::array<double, kColorCount>, 64> cell_dists { };
                    for (int sub_y = 0; sub_y < grid.tile_h; ++sub_y) {
                        for (int sub_x = 0; sub_x < grid.tile_w; ++sub_x) {
                            const int char_x = base_cx + sub_x;
                            const int char_y = base_cy + sub_y;
                            if (!grid.IsCellInsideCrop(char_x, char_y)) {
                                continue;
                            }
                            const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_dists);
                            const EcmBankChoice choice = SolveCellEcmBankFromDists(
                                cell_dists, pixel_count, resolved_bg, place.fg);
                            place.sub_banks[static_cast<size_t>((sub_y * grid.tile_w) + sub_x)] = static_cast<uint8_t>(static_cast<unsigned int>(choice.bank) << 6U);
                        }
                    }
                }
                continue;
            }

            std::array<double, kColorCount> tile_errs { };
            std::array<std::vector<uint8_t>, kColorCount> candidate_banks;
            if (grid.is_ecm) {
                for (int candidate_fg = 0; candidate_fg < max_fg; ++candidate_fg) {
                    candidate_banks[static_cast<size_t>(candidate_fg)].assign(static_cast<size_t>(tile_area), 0U);
                }
            }

            std::array<std::array<double, kColorCount>, 64> cell_dists { };
            for (int sub_y = 0; sub_y < grid.tile_h; ++sub_y) {
                for (int sub_x = 0; sub_x < grid.tile_w; ++sub_x) {
                    const int char_x = base_cx + sub_x;
                    const int char_y = base_cy + sub_y;
                    if (!grid.IsCellInsideCrop(char_x, char_y)) {
                        continue;
                    }
                    const int pixel_count = FillCellPixelDistances(grid, char_x, char_y, cell_dists);
                    const size_t sub_idx = static_cast<size_t>((sub_y * grid.tile_w) + sub_x);
                    for (int candidate_fg = 0; candidate_fg < max_fg; ++candidate_fg) {
                        const size_t fg_slot = static_cast<size_t>(candidate_fg);
                        if (grid.is_ecm) {
                            const EcmBankChoice choice = SolveCellEcmBankFromDists(
                                cell_dists, pixel_count, resolved_bg, candidate_fg);
                            tile_errs[fg_slot] += choice.error;
                            candidate_banks[fg_slot][sub_idx] = static_cast<uint8_t>(static_cast<unsigned int>(choice.bank) << 6U);
                        } else {
                            tile_errs[fg_slot] += ComputeCellErrorForFgFromDists(
                                cell_dists, pixel_count, grid, resolved_bg, candidate_fg);
                        }
                    }
                }
            }

            int best_fg = 0;
            double best_tile_err = std::numeric_limits<double>::max();
            for (int candidate_fg = 0; candidate_fg < max_fg; ++candidate_fg) {
                const double tile_err = tile_errs[static_cast<size_t>(candidate_fg)];
                if (tile_err < best_tile_err) {
                    best_tile_err = tile_err;
                    best_fg = candidate_fg;
                }
            }

            place.fg = static_cast<uint8_t>(best_fg);
            if (grid.is_ecm) {
                place.sub_banks = std::move(candidate_banks[static_cast<size_t>(best_fg)]);
            }
        }
    }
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
    const int work_w = grid.map_w * grid.tile_w * grid.cell_px_w;
    const int work_h = grid.map_h * grid.tile_h * 8;
    std::vector<FloatRgb> err_buf(static_cast<size_t>(work_w * work_h));
    const double max_err_mag = 64.0 * dither_strength;

    for (int py = 0; py < work_h; ++py) {
        const int char_row = py / 8;
        const int local_y = py % 8;
        const int tile_y = char_row / grid.tile_h;
        const int sub_y = char_row % grid.tile_h;

        for (int px_x = 0; px_x < work_w; ++px_x) {
            const int char_col = px_x / grid.cell_px_w;
            const int local_x = px_x % grid.cell_px_w;
            const int tile_x = char_col / grid.tile_w;
            const int sub_x = char_col % grid.tile_w;

            const size_t place_index = static_cast<size_t>((tile_y * grid.map_w) + tile_x);
            SolvedPlacement& place = placements[place_index];
            const int char_x = grid.origin_char_x + char_col;
            const int char_y = grid.origin_char_y + char_row;
            if (!place.active || !grid.IsCellInsideCrop(char_x, char_y)) {
                continue;
            }

            const size_t sub_index = static_cast<size_t>((sub_y * grid.tile_w) + sub_x);
            const RgbPixel base_px = grid.ReadRgb(char_x, char_y, local_x, local_y);
            const FloatRgb& acc_err = err_buf[static_cast<size_t>((py * work_w) + px_x)];

            const int adj_r = std::clamp(
                static_cast<int>(std::lround(static_cast<double>(base_px.r) + std::clamp(acc_err.r, -max_err_mag, max_err_mag))),
                0,
                255);
            const int adj_g = std::clamp(
                static_cast<int>(std::lround(static_cast<double>(base_px.g) + std::clamp(acc_err.g, -max_err_mag, max_err_mag))),
                0,
                255);
            const int adj_b = std::clamp(
                static_cast<int>(std::lround(static_cast<double>(base_px.b) + std::clamp(acc_err.b, -max_err_mag, max_err_mag))),
                0,
                255);
            const RgbPixel target_px {
                static_cast<uint8_t>(adj_r),
                static_cast<uint8_t>(adj_g),
                static_cast<uint8_t>(adj_b),
            };

            const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
            LabColor target_lab { };
            const LabColor* target_lab_ptr = nullptr;
            if (use_lab) {
                target_lab = RgbToLab(target_px.r, target_px.g, target_px.b);
                target_lab_ptr = &target_lab;
            }

            uint8_t chosen_color = 0U;
            if (grid.is_mc_geometry) {
                const uint8_t vmx_hi = static_cast<uint8_t>((static_cast<unsigned int>(place.screen_color) >> 4U) & kColorNibbleMask);
                const uint8_t vmx_lo = static_cast<uint8_t>(place.screen_color & kColorNibbleMask);
                const std::array<uint8_t, 4> legal = grid.is_bitmap_mc
                    ? std::array<uint8_t, 4> {
                          resolved_bg[0],
                          vmx_hi,
                          vmx_lo,
                          static_cast<uint8_t>(place.fg & kColorNibbleMask),
                      }
                    : std::array<uint8_t, 4> {
                          resolved_bg[0],
                          resolved_bg[1],
                          resolved_bg[2],
                          static_cast<uint8_t>(place.fg & kMcColorMask),
                      };
                unsigned int best_pen = 0U;
                double best_dist = std::numeric_limits<double>::max();
                for (unsigned int pen = 0U; pen < 4U; ++pen) {
                    const double dist = ComputeColorDistance(
                        target_px, legal[pen], grid.palette, grid.rgb_metric, target_lab_ptr);
                    if (dist < best_dist) {
                        best_dist = dist;
                        best_pen = pen;
                    }
                }
                chosen_color = legal[best_pen];
                const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
                place.sub_glyphs[sub_index][static_cast<size_t>(local_y)] = static_cast<uint8_t>(
                    place.sub_glyphs[sub_index][static_cast<size_t>(local_y)] | static_cast<uint8_t>(best_pen << shift));
            } else {
                uint8_t bg_color = 0U;
                uint8_t fg_color = 1U;
                if (grid.is_bitmap_hr) {
                    bg_color = static_cast<uint8_t>(place.screen_color & kColorNibbleMask);
                    fg_color = static_cast<uint8_t>((static_cast<unsigned int>(place.screen_color) >> 4U) & kColorNibbleMask);
                } else {
                    const int bank = grid.is_ecm
                        ? static_cast<int>((static_cast<unsigned int>(place.sub_banks[sub_index]) >> 6U) & 0x03U)
                        : 0;
                    bg_color = resolved_bg[static_cast<size_t>(bank)];
                    fg_color = place.fg;
                }
                const double dist_bg = ComputeColorDistance(
                    target_px, bg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
                const double dist_fg = ComputeColorDistance(
                    target_px, fg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
                const bool is_fg = dist_fg < dist_bg;
                chosen_color = is_fg ? fg_color : bg_color;
                if (is_fg) {
                    const unsigned int shift = static_cast<unsigned int>(7 - local_x);
                    place.sub_glyphs[sub_index][static_cast<size_t>(local_y)] = static_cast<uint8_t>(
                        place.sub_glyphs[sub_index][static_cast<size_t>(local_y)] | static_cast<uint8_t>(1U << shift));
                }
            }

            const RgbPixel& chosen_rgb = grid.palette.rgb[static_cast<size_t>(chosen_color)];
            const double err_r = std::clamp(
                (static_cast<double>(adj_r) - static_cast<double>(chosen_rgb.r)) * dither_strength,
                -max_err_mag,
                max_err_mag);
            const double err_g = std::clamp(
                (static_cast<double>(adj_g) - static_cast<double>(chosen_rgb.g)) * dither_strength,
                -max_err_mag,
                max_err_mag);
            const double err_b = std::clamp(
                (static_cast<double>(adj_b) - static_cast<double>(chosen_rgb.b)) * dither_strength,
                -max_err_mag,
                max_err_mag);

            const auto diffuse = [&](int nx, int ny, double weight) {
                if (nx < 0 || nx >= work_w || ny < 0 || ny >= work_h) {
                    return;
                }
                FloatRgb& dst = err_buf[static_cast<size_t>((ny * work_w) + nx)];
                dst.r = std::clamp(dst.r + (err_r * weight), -max_err_mag, max_err_mag);
                dst.g = std::clamp(dst.g + (err_g * weight), -max_err_mag, max_err_mag);
                dst.b = std::clamp(dst.b + (err_b * weight), -max_err_mag, max_err_mag);
            };

            diffuse(px_x + 1, py, 7.0 / 16.0);
            diffuse(px_x - 1, py + 1, 3.0 / 16.0);
            diffuse(px_x, py + 1, 5.0 / 16.0);
            diffuse(px_x + 1, py + 1, 1.0 / 16.0);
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
    const std::vector<int>& koala_hi_colors,
    std::vector<SolvedPlacement>& placements)
{
    const double dither_strength = static_cast<double>(std::clamp(options.ditherStrength, 0, 100)) / 100.0;
    const bool is_dither_disabled = (options.ditherMode == vchar64::ImageDitherMode::kNone) || (dither_strength <= 0.0);

    if (use_koala_cell_path && is_dither_disabled) {
        const std::array<uint8_t, 3> d02x = { resolved_bg[0], resolved_bg[1], resolved_bg[2] };
        for (int tile_y = 0; tile_y < grid.map_h; ++tile_y) {
            for (int tile_x = 0; tile_x < grid.map_w; ++tile_x) {
                const size_t place_index = static_cast<size_t>((tile_y * grid.map_w) + tile_x);
                SolvedPlacement& place = placements[place_index];
                if (!place.active) {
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
                        cell_colors[static_cast<size_t>((local_y * 4) + local_x)] = static_cast<int>(grid.ReadColorIndex(char_x, char_y, local_x, local_y));
                    }
                }
                QuantizeKoalaCell(
                    cell_colors,
                    d02x,
                    static_cast<int>(place.fg),
                    koala_hi_colors[place_index],
                    options.colorMetric,
                    grid.palette,
                    place.sub_glyphs[0]);
            }
        }
        return;
    }

    if (!is_dither_disabled && options.ditherMode == vchar64::ImageDitherMode::kFloydSteinberg) {
        QuantizePlacementsFloydSteinberg(grid, resolved_bg, dither_strength, placements);
        return;
    }

    for (int tile_y = 0; tile_y < grid.map_h; ++tile_y) {
        for (int tile_x = 0; tile_x < grid.map_w; ++tile_x) {
            const size_t place_index = static_cast<size_t>((tile_y * grid.map_w) + tile_x);
            SolvedPlacement& place = placements[place_index];
            if (!place.active) {
                continue;
            }
            const int base_cx = grid.origin_char_x + (tile_x * grid.tile_w);
            const int base_cy = grid.origin_char_y + (tile_y * grid.tile_h);

            for (int sub_y = 0; sub_y < grid.tile_h; ++sub_y) {
                for (int sub_x = 0; sub_x < grid.tile_w; ++sub_x) {
                    const int char_x = base_cx + sub_x;
                    const int char_y = base_cy + sub_y;
                    if (!grid.IsCellInsideCrop(char_x, char_y)) {
                        continue;
                    }
                    const size_t sub_index = static_cast<size_t>((sub_y * grid.tile_w) + sub_x);
                    const int bank = grid.is_ecm
                        ? static_cast<int>((static_cast<unsigned int>(place.sub_banks[sub_index]) >> 6U) & 0x03U)
                        : 0;

                    for (int local_y = 0; local_y < 8; ++local_y) {
                        uint8_t byte_val = 0U;
                        for (int local_x = 0; local_x < grid.cell_px_w; ++local_x) {
                            RgbPixel target_px = grid.ReadRgb(char_x, char_y, local_x, local_y);
                            if (!is_dither_disabled
                                && (options.ditherMode == vchar64::ImageDitherMode::kBayer2x2
                                    || options.ditherMode == vchar64::ImageDitherMode::kBayer4x4)) {
                                double norm_threshold = 0.0;
                                if (options.ditherMode == vchar64::ImageDitherMode::kBayer2x2) {
                                    const int mat = kBayer2x2[static_cast<size_t>(local_y & 1)][static_cast<size_t>(local_x & 1)];
                                    norm_threshold = ((static_cast<double>(mat) + 0.5) / 4.0) - 0.5;
                                } else {
                                    const int mat = kBayer4x4[static_cast<size_t>(local_y & 3)][static_cast<size_t>(local_x & 3)];
                                    norm_threshold = ((static_cast<double>(mat) + 0.5) / 16.0) - 0.5;
                                }
                                const double delta = norm_threshold * 64.0 * dither_strength;
                                target_px.r = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_px.r) + delta)), 0, 255));
                                target_px.g = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_px.g) + delta)), 0, 255));
                                target_px.b = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<double>(target_px.b) + delta)), 0, 255));
                            }

                            const bool use_lab = (grid.rgb_metric == vchar64::ColorDistanceMetric::kPerceptualLab);
                            LabColor target_lab { };
                            const LabColor* target_lab_ptr = nullptr;
                            if (use_lab) {
                                target_lab = RgbToLab(target_px.r, target_px.g, target_px.b);
                                target_lab_ptr = &target_lab;
                            }

                            if (grid.is_mc_geometry) {
                                const uint8_t vmx_hi = static_cast<uint8_t>((static_cast<unsigned int>(place.screen_color) >> 4U) & kColorNibbleMask);
                                const uint8_t vmx_lo = static_cast<uint8_t>(place.screen_color & kColorNibbleMask);
                                const std::array<uint8_t, 4> legal = grid.is_bitmap_mc
                                    ? std::array<uint8_t, 4> {
                                          resolved_bg[0],
                                          vmx_hi,
                                          vmx_lo,
                                          static_cast<uint8_t>(place.fg & kColorNibbleMask),
                                      }
                                    : std::array<uint8_t, 4> {
                                          resolved_bg[0],
                                          resolved_bg[1],
                                          resolved_bg[2],
                                          static_cast<uint8_t>(place.fg & kMcColorMask),
                                      };
                                unsigned int best_pen = 0U;
                                double best_dist = std::numeric_limits<double>::max();
                                for (unsigned int pen = 0U; pen < 4U; ++pen) {
                                    const double dist = ComputeColorDistance(
                                        target_px, legal[pen], grid.palette, grid.rgb_metric, target_lab_ptr);
                                    if (dist < best_dist) {
                                        best_dist = dist;
                                        best_pen = pen;
                                    }
                                }
                                const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
                                byte_val = static_cast<uint8_t>(byte_val | static_cast<uint8_t>(best_pen << shift));
                            } else {
                                const uint8_t bg_color = grid.is_bitmap_hr
                                    ? static_cast<uint8_t>(place.screen_color & kColorNibbleMask)
                                    : resolved_bg[static_cast<size_t>(bank)];
                                const uint8_t fg_color = grid.is_bitmap_hr
                                    ? static_cast<uint8_t>((static_cast<unsigned int>(place.screen_color) >> 4U) & kColorNibbleMask)
                                    : place.fg;
                                const double dist_bg = ComputeColorDistance(
                                    target_px, bg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
                                const double dist_fg = ComputeColorDistance(
                                    target_px, fg_color, grid.palette, grid.rgb_metric, target_lab_ptr);
                                if (dist_fg < dist_bg) {
                                    const unsigned int shift = static_cast<unsigned int>(7 - local_x);
                                    byte_val = static_cast<uint8_t>(byte_val | static_cast<uint8_t>(1U << shift));
                                }
                            }
                        }
                        place.sub_glyphs[sub_index][static_cast<size_t>(local_y)] = byte_val;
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
    const UniqueGlyphEntry& a,
    const UniqueGlyphEntry& b,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const PaletteInfo& palette,
    double cutoff) noexcept
{
    if (grid.is_bitmap_hr) {
        const uint8_t a_lo = static_cast<uint8_t>(a.rep_screen_color & kColorNibbleMask);
        const uint8_t a_hi = static_cast<uint8_t>((static_cast<unsigned int>(a.rep_screen_color) >> 4U) & kColorNibbleMask);
        const uint8_t b_lo = static_cast<uint8_t>(b.rep_screen_color & kColorNibbleMask);
        const uint8_t b_hi = static_cast<uint8_t>((static_cast<unsigned int>(b.rep_screen_color) >> 4U) & kColorNibbleMask);
        const double bit_weight = 0.5
                * (palette.lab_dist_sq[static_cast<size_t>(a_lo)][static_cast<size_t>(a_hi)]
                    + palette.lab_dist_sq[static_cast<size_t>(b_lo)][static_cast<size_t>(b_hi)])
            + 1.0;
        uint64_t bits_a = 0ULL;
        uint64_t bits_b = 0ULL;
        std::memcpy(&bits_a, a.glyph.data(), sizeof(uint64_t));
        std::memcpy(&bits_b, b.glyph.data(), sizeof(uint64_t));
        return static_cast<double>(std::popcount(bits_a ^ bits_b)) * bit_weight;
    }

    if (!grid.is_mc_geometry) {
        uint64_t bits_a = 0ULL;
        uint64_t bits_b = 0ULL;
        std::memcpy(&bits_a, a.glyph.data(), sizeof(uint64_t));
        std::memcpy(&bits_b, b.glyph.data(), sizeof(uint64_t));
        return static_cast<double>(std::popcount(bits_a ^ bits_b));
    }

    const std::array<uint8_t, 4> a_colors = grid.is_bitmap_mc
        ? std::array<uint8_t, 4> {
              resolved_bg[0],
              static_cast<uint8_t>((static_cast<unsigned int>(a.rep_screen_color) >> 4U) & kColorNibbleMask),
              static_cast<uint8_t>(a.rep_screen_color & kColorNibbleMask),
              static_cast<uint8_t>(a.rep_fg & kColorNibbleMask),
          }
        : std::array<uint8_t, 4> {
              resolved_bg[0],
              resolved_bg[1],
              resolved_bg[2],
              a.rep_fg,
          };
    const std::array<uint8_t, 4> b_colors = grid.is_bitmap_mc
        ? std::array<uint8_t, 4> {
              resolved_bg[0],
              static_cast<uint8_t>((static_cast<unsigned int>(b.rep_screen_color) >> 4U) & kColorNibbleMask),
              static_cast<uint8_t>(b.rep_screen_color & kColorNibbleMask),
              static_cast<uint8_t>(b.rep_fg & kColorNibbleMask),
          }
        : std::array<uint8_t, 4> {
              resolved_bg[0],
              resolved_bg[1],
              resolved_bg[2],
              b.rep_fg,
          };

    double err = 0.0;
    for (size_t row = 0U; row < 8U; ++row) {
        const uint8_t ba = a.glyph[row];
        const uint8_t bb = b.glyph[row];
        if (ba == bb) {
            continue;
        }
        for (unsigned int pair = 0U; pair < 4U; ++pair) {
            const unsigned int shift = 6U - (pair * 2U);
            const size_t pa = static_cast<size_t>((static_cast<unsigned int>(ba) >> shift) & 0x03U);
            const size_t pb = static_cast<size_t>((static_cast<unsigned int>(bb) >> shift) & 0x03U);
            if (pa == pb) {
                continue;
            }
            // Evaluate symmetric cross-palette substitution error for both Text and
            // Bitmap Multicolor so contrasting pens never collapse to zero cost.
            const double err_a = palette.lab_dist_sq[static_cast<size_t>(a_colors[pa])][static_cast<size_t>(a_colors[pb])];
            const double err_b = palette.lab_dist_sq[static_cast<size_t>(b_colors[pb])][static_cast<size_t>(b_colors[pa])];
            err += (0.5 * (err_a + err_b)) + 1.0;
            if (err >= cutoff) {
                return err;
            }
        }
    }
    return err;
}

[[nodiscard]] std::vector<int> MergeGlyphsToBudget(
    const std::vector<UniqueGlyphEntry>& entries,
    int target_count,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const PaletteInfo& palette,
    std::vector<int>& out_survivors)
{
    std::vector<int> weights(entries.size(), 0);
    for (size_t entry_index = 0U; entry_index < entries.size(); ++entry_index) {
        weights[entry_index] = entries[entry_index].weight;
    }

    return vchar64::mergeItemsToBudget(
        weights,
        kPreClusterCharThreshold,
        target_count,
        [&](int lhs, int rhs, double cutoff) -> double {
            return ComputeGlyphPairError(
                entries[static_cast<size_t>(lhs)],
                entries[static_cast<size_t>(rhs)],
                grid,
                resolved_bg,
                palette,
                cutoff);
        },
        out_survivors);
}

[[nodiscard]] std::vector<uint8_t> RenderTilePixels(
    const UniqueTileEntry& tile,
    int tile_area,
    const State::CharsetBuffer& charset,
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    bool color_agnostic)
{
    static constexpr std::array<uint8_t, 4> kCanonicalMcPalette = { 0U, 2U, 5U, 1U };
    static constexpr std::array<uint8_t, 4> kCanonicalEcmBgPalette = { 0U, 2U, 5U, 6U };

    const size_t pixels_per_cell = grid.is_mc_geometry ? 32U : 64U;
    std::vector<uint8_t> out(static_cast<size_t>(tile_area) * pixels_per_cell, 0U);
    const uint8_t fg_color = grid.is_text_mc
        ? static_cast<uint8_t>(tile.visual_fg & kMcColorMask)
        : static_cast<uint8_t>(tile.visual_fg & kColorNibbleMask);
    const uint8_t vmx_hi = static_cast<uint8_t>((static_cast<unsigned int>(tile.visual_screen_color) >> 4U) & kColorNibbleMask);
    const uint8_t vmx_lo = static_cast<uint8_t>(tile.visual_screen_color & kColorNibbleMask);

    for (int sub = 0; sub < tile_area; ++sub) {
        const uint16_t raw_char = tile.row_chars[static_cast<size_t>(sub)];
        const int bank = grid.is_ecm ? static_cast<int>((static_cast<unsigned int>(raw_char) >> 6U) & 0x03U) : 0;
        const int phys = grid.is_ecm ? static_cast<int>(raw_char & kEcmPhysMask) : static_cast<int>(raw_char);
        const uint8_t bg_color = color_agnostic
            ? (grid.is_ecm ? kCanonicalEcmBgPalette[static_cast<size_t>(bank)] : uint8_t { 0U })
            : (grid.is_bitmap_hr ? vmx_lo : resolved_bg[static_cast<size_t>(bank)]);
        const uint8_t hires_fg_color = color_agnostic
            ? uint8_t { 1U }
            : (grid.is_bitmap_hr ? vmx_hi : fg_color);
        const size_t glyph_base = static_cast<size_t>(phys) * 8U;
        if (glyph_base + 8U > charset.size()) {
            continue;
        }
        const size_t dst_cell_base = static_cast<size_t>(sub) * pixels_per_cell;

        for (size_t row = 0U; row < 8U; ++row) {
            const uint8_t byte_val = charset[glyph_base + row];
            if (grid.is_mc_geometry) {
                const std::array<uint8_t, 4> mc_colors = color_agnostic
                    ? kCanonicalMcPalette
                    : (grid.is_bitmap_mc
                              ? std::array<uint8_t, 4> { resolved_bg[0], vmx_hi, vmx_lo, fg_color }
                              : std::array<uint8_t, 4> { resolved_bg[0], resolved_bg[1], resolved_bg[2], fg_color });
                for (unsigned int pair = 0U; pair < 4U; ++pair) {
                    const unsigned int shift = 6U - (pair * 2U);
                    const unsigned int pen = (static_cast<unsigned int>(byte_val) >> shift) & 0x03U;
                    out[dst_cell_base + (row * 4U) + pair] = mc_colors[pen];
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    const bool is_fg = ((static_cast<unsigned int>(byte_val) >> (7U - bit)) & 0x01U) != 0U;
                    out[dst_cell_base + (row * 8U) + bit] = is_fg ? hires_fg_color : bg_color;
                }
            }
        }
    }
    return out;
}

[[nodiscard]] double ComputeRenderedTileError(
    const std::vector<uint8_t>& px_a,
    const std::vector<uint8_t>& px_b,
    const PaletteInfo& palette,
    double cutoff) noexcept
{
    double err = 0.0;
    const size_t count = px_a.size();
    for (size_t pixel_index = 0U; pixel_index < count; ++pixel_index) {
        const uint8_t ca = px_a[pixel_index];
        const uint8_t cb = px_b[pixel_index];
        if (ca != cb) {
            err += palette.lab_dist_sq[static_cast<size_t>(ca)][static_cast<size_t>(cb)];
            if (err >= cutoff) {
                return err;
            }
        }
    }
    return err;
}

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
    std::vector<std::vector<uint8_t>> rendered;
    rendered.reserve(tiles.size());
    std::vector<int> weights(tiles.size(), 0);
    for (size_t tile_index = 0U; tile_index < tiles.size(); ++tile_index) {
        rendered.push_back(RenderTilePixels(tiles[tile_index], tile_area, charset, grid, resolved_bg, color_agnostic));
        weights[tile_index] = tiles[tile_index].weight;
    }

    return vchar64::mergeItemsToBudget(
        weights,
        kPreClusterTileThreshold,
        max_allowed_tiles,
        [&](int lhs, int rhs, double cutoff) -> double {
            return ComputeRenderedTileError(
                rendered[static_cast<size_t>(lhs)],
                rendered[static_cast<size_t>(rhs)],
                palette,
                cutoff);
        },
        out_survivors);
}

// Pass 3: Deduplicates solved cell glyphs (or assigns sequential slots), clamps or
// lossily merges down to `char_limit` (64 in ECM, 4,096 in Bitmap, 256 otherwise),
// and updates each placement's `sub_phys` indices. Returns the assembled charset buffer.
[[nodiscard]] State::CharsetBuffer BuildCharsetFromPlacements(
    const SampleGrid& grid,
    const std::array<uint8_t, 4>& resolved_bg,
    const vchar64::ImageConversionOptions& options,
    std::vector<SolvedPlacement>& placements,
    vchar64::ImageConversionStats& stats)
{
    const int tile_area = grid.tile_w * grid.tile_h;
    const int total_placements = grid.map_w * grid.map_h;
    const int max_legal_chars = grid.is_ecm
        ? State::ECM_CHAR_COUNT
        : (grid.is_bitmap ? State::kMaxBitmapChars : 256);
    const int char_limit = std::clamp(options.maxChars, 1, max_legal_chars);
    stats.charLimit = char_limit;

    int inactive_placements = 0;
    for (const SolvedPlacement& place : placements) {
        if (!place.active) {
            ++inactive_placements;
        }
    }
    const bool has_inactive_placements = inactive_placements > 0;

    if (!options.deduplicateChars) {
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(grid.is_bitmap ? char_limit : 256);
        int next_slot = has_inactive_placements ? 1 : 0;
        for (SolvedPlacement& place : placements) {
            if (!place.active) {
                continue;
            }
            for (int sub = 0; sub < tile_area; ++sub) {
                const int slot = next_slot++;
                if (slot < char_limit) {
                    std::copy_n(
                        place.sub_glyphs[static_cast<size_t>(sub)].data(),
                        8U,
                        charset.data() + (static_cast<size_t>(slot) * 8U));
                    place.sub_phys[static_cast<size_t>(sub)] = static_cast<uint16_t>(slot);
                } else {
                    stats.exceededCharLimit = true;
                    place.sub_phys[static_cast<size_t>(sub)] = static_cast<uint16_t>(char_limit - 1);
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
        if (grid.is_bitmap_hr) {
            blank_entry.rep_screen_color = PackScreenColor(grid.alpha_matte_color, grid.alpha_matte_color);
        }
        glyph_to_id.emplace(0ULL, 0);
        unique_glyphs.push_back(blank_entry);
    }

    std::vector<int> placement_sub_ids(static_cast<size_t>(total_placements * tile_area), 0);
    for (int place_index = 0; place_index < total_placements; ++place_index) {
        const SolvedPlacement& place = placements[static_cast<size_t>(place_index)];
        if (!place.active) {
            continue;
        }
        for (int sub = 0; sub < tile_area; ++sub) {
            const State::CharGlyph& glyph = place.sub_glyphs[static_cast<size_t>(sub)];
            uint64_t key = 0ULL;
            std::memcpy(&key, glyph.data(), sizeof(uint64_t));

            const auto found = glyph_to_id.find(key);
            int gid = 0;
            if (found != glyph_to_id.end()) {
                gid = found->second;
            } else {
                gid = static_cast<int>(unique_glyphs.size());
                glyph_to_id.emplace(key, gid);
                UniqueGlyphEntry entry;
                entry.glyph = glyph;
                unique_glyphs.push_back(entry);
            }
            UniqueGlyphEntry& u_entry = unique_glyphs[static_cast<size_t>(gid)];
            if (u_entry.weight < kReservedBlankWeight) {
                u_entry.weight++;
            }
            if (grid.is_text_mc) {
                u_entry.mc_fg_hist[static_cast<size_t>(place.fg & kMcColorMask)]++;
            } else if (grid.is_bitmap_mc) {
                u_entry.mc_fg_hist[static_cast<size_t>(place.fg & kColorNibbleMask)]++;
            }
            if (grid.is_bitmap) {
                u_entry.vmx_hi_hist[static_cast<size_t>((static_cast<unsigned int>(place.screen_color) >> 4U) & kColorNibbleMask)]++;
                u_entry.vmx_lo_hist[static_cast<size_t>(place.screen_color & kColorNibbleMask)]++;
            }
            placement_sub_ids[static_cast<size_t>((place_index * tile_area) + sub)] = gid;
        }
    }

    if (unique_glyphs.empty()) {
        unique_glyphs.push_back(UniqueGlyphEntry { });
    }

    if (grid.is_mc_geometry || grid.is_bitmap) {
        const int fg_limit = grid.is_text_mc ? 8 : kColorCount;
        for (UniqueGlyphEntry& u_entry : unique_glyphs) {
            if (grid.is_mc_geometry) {
                int best_fg = 0;
                int best_count = -1;
                for (int color = 0; color < fg_limit; ++color) {
                    if (u_entry.mc_fg_hist[static_cast<size_t>(color)] > best_count) {
                        best_count = u_entry.mc_fg_hist[static_cast<size_t>(color)];
                        best_fg = color;
                    }
                }
                u_entry.rep_fg = static_cast<uint8_t>(best_fg);
            }
            if (grid.is_bitmap) {
                int best_hi = 1;
                int best_hi_count = 0;
                int best_lo = 0;
                int best_lo_count = 0;
                for (int color = 0; color < kColorCount; ++color) {
                    if (u_entry.vmx_hi_hist[static_cast<size_t>(color)] > best_hi_count) {
                        best_hi_count = u_entry.vmx_hi_hist[static_cast<size_t>(color)];
                        best_hi = color;
                    }
                    if (u_entry.vmx_lo_hist[static_cast<size_t>(color)] > best_lo_count) {
                        best_lo_count = u_entry.vmx_lo_hist[static_cast<size_t>(color)];
                        best_lo = color;
                    }
                }
                if (best_hi_count > 0 || best_lo_count > 0) {
                    u_entry.rep_screen_color = PackScreenColor(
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
        for (int gid = 0; gid < final_count; ++gid) {
            std::copy_n(
                unique_glyphs[static_cast<size_t>(gid)].glyph.data(),
                8U,
                charset.data() + (static_cast<size_t>(gid) * 8U));
        }
        for (int place_index = 0; place_index < total_placements; ++place_index) {
            SolvedPlacement& place = placements[static_cast<size_t>(place_index)];
            if (!place.active) {
                continue;
            }
            for (int sub = 0; sub < tile_area; ++sub) {
                const int gid = placement_sub_ids[static_cast<size_t>((place_index * tile_area) + sub)];
                place.sub_phys[static_cast<size_t>(sub)] = static_cast<uint16_t>(std::min(gid, final_count - 1));
            }
        }
        return charset;
    }

    std::vector<int> survivors;
    const std::vector<int> gid_remap = MergeGlyphsToBudget(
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
        const int orig_gid = survivors[static_cast<size_t>(slot)];
        std::copy_n(
            unique_glyphs[static_cast<size_t>(orig_gid)].glyph.data(),
            8U,
            charset.data() + (static_cast<size_t>(slot) * 8U));
    }
    const uint16_t blank_phys_slot = static_cast<uint16_t>(gid_remap[0]);
    for (int place_index = 0; place_index < total_placements; ++place_index) {
        SolvedPlacement& place = placements[static_cast<size_t>(place_index)];
        if (!place.active) {
            std::fill(place.sub_phys.begin(), place.sub_phys.end(), blank_phys_slot);
            continue;
        }
        for (int sub = 0; sub < tile_area; ++sub) {
            const int gid = placement_sub_ids[static_cast<size_t>((place_index * tile_area) + sub)];
            place.sub_phys[static_cast<size_t>(sub)] = static_cast<uint16_t>(gid_remap[static_cast<size_t>(gid)]);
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
    const int tile_area = grid.tile_w * grid.tile_h;
    const int total_placements = grid.map_w * grid.map_h;
    const int max_allowed_tiles = State::maxAllowedTiles(options.characterMode);
    const size_t row_bytes = static_cast<size_t>(tile_area) * sizeof(uint16_t);
    const uint8_t inactive_screen_color = grid.is_bitmap_hr
        ? PackScreenColor(grid.alpha_matte_color, grid.alpha_matte_color)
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
    for (const SolvedPlacement& place : placements) {
        if (!place.active) {
            if (inactive_placements == 0) {
                blank_char_entry = grid.is_ecm
                    ? static_cast<uint16_t>(place.sub_phys[0] & kEcmPhysMask)
                    : place.sub_phys[0];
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

    for (int place_index = 0; place_index < total_placements; ++place_index) {
        const SolvedPlacement& place = placements[static_cast<size_t>(place_index)];
        const uint8_t encoded_fg = grid.is_text_mc
            ? static_cast<uint8_t>((place.fg & kMcColorMask) | kMcBit3Flag)
            : static_cast<uint8_t>(place.fg & kColorNibbleMask);
        if (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR && place.active) {
            color_cells[static_cast<size_t>(place_index)] = encoded_fg;
            if (grid.is_bitmap) {
                screen_color_cells[static_cast<size_t>(place_index)] = place.screen_color;
            }
        }
        if (!place.active) {
            continue;
        }

        std::vector<uint16_t> row_chars(static_cast<size_t>(tile_area));
        for (int sub = 0; sub < tile_area; ++sub) {
            row_chars[static_cast<size_t>(sub)] = grid.is_ecm
                ? static_cast<uint16_t>((place.sub_banks[static_cast<size_t>(sub)] & kEcmBankMask)
                      | (place.sub_phys[static_cast<size_t>(sub)] & kEcmPhysMask))
                : place.sub_phys[static_cast<size_t>(sub)];
        }
        const uint8_t gated_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? encoded_fg
            : State::TILE_COLORS_DEFAULT;
        const uint8_t gated_screen_color = (grid.is_bitmap && options.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
            ? place.screen_color
            : State::kDefaultScreenColor;
        const uint8_t visual_fg = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? stats.resolvedGlobalForeground
            : encoded_fg;
        const uint8_t visual_screen_color = (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL)
            ? solved_global_screen_color
            : place.screen_color;

        if (!options.deduplicateTiles) {
            placement_tile_ids[static_cast<size_t>(place_index)] = static_cast<int>(unique_tiles.size());
            unique_tiles.push_back(UniqueTileEntry {
                std::move(row_chars),
                gated_color,
                gated_screen_color,
                visual_fg,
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
        int tid = 0;
        if (found != tile_to_id.end()) {
            tid = found->second;
        } else {
            tid = static_cast<int>(unique_tiles.size());
            tile_to_id.emplace(std::move(key), tid);
            unique_tiles.push_back(UniqueTileEntry {
                std::move(row_chars),
                gated_color,
                gated_screen_color,
                visual_fg,
                visual_screen_color,
                0,
            });
        }
        if (unique_tiles[static_cast<size_t>(tid)].weight < kReservedBlankWeight) {
            unique_tiles[static_cast<size_t>(tid)].weight++;
        }
        placement_tile_ids[static_cast<size_t>(place_index)] = tid;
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
        const std::vector<int> tid_remap = MergeTilesToBudget(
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
        for (int place_index = 0; place_index < total_placements; ++place_index) {
            const int tid = placements[static_cast<size_t>(place_index)].active
                ? placement_tile_ids[static_cast<size_t>(place_index)]
                : 0;
            map_cells[static_cast<size_t>(place_index)] = static_cast<uint16_t>(tid_remap[static_cast<size_t>(tid)]);
        }
    } else {
        stats.exceededTileLimit = (unique_tile_count > max_allowed_tiles);
        final_tile_count = std::min(unique_tile_count, max_allowed_tiles);
        tile_table.resize(static_cast<size_t>(final_tile_count) * static_cast<size_t>(tile_area));
        for (int tid = 0; tid < final_tile_count; ++tid) {
            const UniqueTileEntry& tile = unique_tiles[static_cast<size_t>(tid)];
            std::copy_n(
                tile.row_chars.data(),
                static_cast<size_t>(tile_area),
                tile_table.data() + (static_cast<size_t>(tid) * static_cast<size_t>(tile_area)));
            tile_colors[static_cast<size_t>(tid)] = tile.gated_color;
            if (grid.is_bitmap) {
                tile_screen_colors[static_cast<size_t>(tid)] = tile.gated_screen_color;
            }
        }
        for (int place_index = 0; place_index < total_placements; ++place_index) {
            if (placements[static_cast<size_t>(place_index)].active) {
                const int tid = placement_tile_ids[static_cast<size_t>(place_index)];
                map_cells[static_cast<size_t>(place_index)] = static_cast<uint16_t>(std::min(tid, final_tile_count - 1));
            }
        }
    }

    stats.finalTileCount = final_tile_count;

    auto state = std::make_unique<State>();
    state->setLoadedFilenameDirect(document_name);

    State::TileProperties tile_props;
    tile_props.size = QSize(grid.tile_w, grid.tile_h);
    tile_props.interleaved = 1;
    tile_props.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_props.tileCount = final_tile_count;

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
            QSize(grid.map_w, grid.map_h),
            std::move(maps),
            std::move(color_maps),
            tile_props,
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
    int chars_w,
    int chars_h,
    int cell_px_w,
    const vchar64::ImageConversionOptions& options,
    const QString& document_name,
    const PaletteInfo& palette)
{
    if (options.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::UnsupportedFormat,
            QStringLiteral("Per-character-definition foreground color mode is not supported by image import"));
    }

    const bool is_text_mc = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR);
    const bool is_ecm = (options.characterMode == State::CHARACTER_MODE_EXTENDED_COLOR);
    const bool is_bitmap_hr = (options.characterMode == State::CHARACTER_MODE_BITMAP_HIRES);
    const bool is_bitmap_mc = (options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_bitmap = is_bitmap_hr || is_bitmap_mc;
    const bool is_mc_geometry = is_text_mc || is_bitmap_mc;
    const int tile_w = std::clamp(options.tileSize.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_h = std::clamp(options.tileSize.height(), 1, State::MAX_TILE_HEIGHT);
    const int tile_area = tile_w * tile_h;

    const QRect full_char_rect(0, 0, chars_w, chars_h);
    const QRect crop_rect = options.sourceCharRegion.isEmpty()
        ? full_char_rect
        : options.sourceCharRegion.normalized().intersected(full_char_rect);
    if (crop_rect.isEmpty()) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cropped character region is empty or outside canvas bounds"));
    }

    const int map_w = options.preserveFullCanvasMap
        ? ((chars_w + tile_w - 1) / tile_w)
        : ((crop_rect.width() + tile_w - 1) / tile_w);
    const int map_h = options.preserveFullCanvasMap
        ? ((chars_h + tile_h - 1) / tile_h)
        : ((crop_rect.height() + tile_h - 1) / tile_h);

    if (map_w <= 0 || map_h <= 0 || map_w > State::kMaxMapDim || map_h > State::kMaxMapDim) {
        return vchar64::Result<vchar64::ImageConversionOutput>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Output map dimensions (%1x%2) out of bounds").arg(map_w).arg(map_h));
    }

    const vchar64::ColorDistanceMetric rgb_metric = (options.colorMetric == vchar64::ColorDistanceMetric::kPaletteCycle
                                                        || options.colorMetric == vchar64::ColorDistanceMetric::kNeighbor)
        ? vchar64::ColorDistanceMetric::kPerceptualLab
        : options.colorMetric;

    const SampleGrid grid {
        sample_rgb,
        sample_indices,
        chars_w,
        chars_h,
        cell_px_w,
        chars_w * cell_px_w,
        crop_rect,
        options.preserveFullCanvasMap ? 0 : crop_rect.x(),
        options.preserveFullCanvasMap ? 0 : crop_rect.y(),
        map_w,
        map_h,
        tile_w,
        tile_h,
        is_mc_geometry,
        is_text_mc,
        is_ecm,
        is_bitmap_hr,
        is_bitmap_mc,
        is_bitmap,
        options.alphaMatteColor,
        palette,
        rgb_metric,
    };

    const std::array<int, kColorCount> crop_histogram = BuildCropColorHistogram(grid, options.colorMetric);
    std::array<uint8_t, 4> resolved_bg = ResolveSharedRegisters(crop_histogram, options);

    const int total_placements = map_w * map_h;
    std::vector<SolvedPlacement> placements(static_cast<size_t>(total_placements));
    for (int tile_y = 0; tile_y < map_h; ++tile_y) {
        for (int tile_x = 0; tile_x < map_w; ++tile_x) {
            SolvedPlacement& place = placements[static_cast<size_t>((tile_y * map_w) + tile_x)];
            place.sub_banks.assign(static_cast<size_t>(tile_area), 0U);
            place.sub_glyphs.resize(static_cast<size_t>(tile_area));
            place.sub_phys.assign(static_cast<size_t>(tile_area), 0U);

            const int base_cx = grid.origin_char_x + (tile_x * tile_w);
            const int base_cy = grid.origin_char_y + (tile_y * tile_h);
            place.active = !options.preserveFullCanvasMap
                || QRect(base_cx, base_cy, tile_w, tile_h).intersects(crop_rect);
        }
    }

    uint8_t solved_global_fg = is_text_mc
        ? static_cast<uint8_t>(options.manualGlobalForeground & kMcColorMask)
        : static_cast<uint8_t>(options.manualGlobalForeground & kColorNibbleMask);
    uint8_t solved_global_screen_color = PackScreenColor(resolved_bg[1], resolved_bg[2]);

    if (is_bitmap_hr) {
        if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
            if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
                resolved_bg[1] = static_cast<uint8_t>(options.manualBgColors[1] & kColorNibbleMask);
                resolved_bg[2] = static_cast<uint8_t>(options.manualBgColors[2] & kColorNibbleMask);
            } else {
                const BitmapHiResPair global_pair = SolveGlobalBitmapHiResPair(grid, crop_histogram);
                resolved_bg[1] = global_pair.vmx_hi;
                resolved_bg[2] = global_pair.vmx_lo;
            }
            solved_global_screen_color = PackScreenColor(resolved_bg[1], resolved_bg[2]);
        }
    } else if (is_bitmap_mc) {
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
            solved_global_screen_color = PackScreenColor(resolved_bg[1], resolved_bg[2]);
        }
    } else if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL
        && options.registerMode != vchar64::RegisterSelectionMode::kManual) {
        solved_global_fg = SolveGlobalForeground(grid, resolved_bg);
    }

    // Strictly restrict Text MC Koala cell heuristics to CHARACTER_MODE_MULTICOLOR so
    // indexed Bitmap Multicolor conversions are never hijacked by Text MC 0..7 color rules.
    const bool use_koala_cell_path = (sample_indices != nullptr)
        && is_text_mc
        && (tile_w == 1)
        && (tile_h == 1)
        && (options.foregroundColorMode != State::FOREGROUND_COLOR_GLOBAL)
        && (options.colorMetric == vchar64::ColorDistanceMetric::kLuminance
            || options.colorMetric == vchar64::ColorDistanceMetric::kPaletteCycle
            || options.colorMetric == vchar64::ColorDistanceMetric::kNeighbor);

    std::vector<int> koala_hi_colors(static_cast<size_t>(total_placements), -1);
    SolveTilePlacements(
        grid,
        resolved_bg,
        options,
        solved_global_fg,
        solved_global_screen_color,
        use_koala_cell_path,
        placements,
        koala_hi_colors);

    QuantizePlacementsToGlyphs(grid, resolved_bg, options, use_koala_cell_path, koala_hi_colors, placements);

    vchar64::ImageConversionStats stats;
    stats.mapSizeChars = QSize(map_w * tile_w, map_h * tile_h);
    stats.mapSizeTiles = QSize(map_w, map_h);
    stats.resolvedBgColors = resolved_bg;

    uint8_t raw_global_fg = 1U;
    if (options.foregroundColorMode == State::FOREGROUND_COLOR_GLOBAL) {
        raw_global_fg = solved_global_fg;
    } else if (options.registerMode == vchar64::RegisterSelectionMode::kManual) {
        raw_global_fg = options.manualGlobalForeground;
    } else {
        std::array<int, kColorCount> fg_freq { };
        for (const SolvedPlacement& place : placements) {
            if (place.active) {
                fg_freq[static_cast<size_t>(place.fg & kColorNibbleMask)]++;
            }
        }
        int top_fg = is_text_mc ? 0 : 1;
        int top_count = -1;
        for (int color = 0; color < kColorCount; ++color) {
            if (fg_freq[static_cast<size_t>(color)] > top_count) {
                top_count = fg_freq[static_cast<size_t>(color)];
                top_fg = color;
            }
        }
        raw_global_fg = static_cast<uint8_t>(top_fg);
    }
    stats.resolvedGlobalForeground = is_text_mc
        ? static_cast<uint8_t>((raw_global_fg & kMcColorMask) | kMcBit3Flag)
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
            const uint8_t scr_hi = static_cast<uint8_t>((static_cast<unsigned int>(koala.screenRam[cell]) >> 4U) & kColorNibbleMask);
            const uint8_t scr_lo = static_cast<uint8_t>(koala.screenRam[cell] & kColorNibbleMask);
            const uint8_t col_ram = static_cast<uint8_t>(koala.colorRam[cell] & kColorNibbleMask);

            for (int py = 0; py < 8; ++py) {
                const uint8_t bitmap_byte = koala.bitmap[(cell * 8U) + static_cast<size_t>(py)];
                for (int pair = 0; pair < 4; ++pair) {
                    const unsigned int shift = static_cast<unsigned int>(6 - (pair * 2));
                    const unsigned int bits = (static_cast<unsigned int>(bitmap_byte) >> shift) & 0x03U;
                    uint8_t color_index = bg_color;
                    switch (bits) {
                    case 1U:
                        color_index = scr_hi;
                        break;
                    case 2U:
                        color_index = scr_lo;
                        break;
                    case 3U:
                        color_index = col_ram;
                        break;
                    default:
                        color_index = bg_color;
                        break;
                    }
                    const size_t dst = static_cast<size_t>(((row * 8) + py) * kKoalaWidth + (col * 4) + pair);
                    indexed.pixels[dst] = color_index;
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
    TargetCanvasGeometry unused_geom;
    return PrepareAdjustedCanvas(source, effective_options, unused_geom);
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

    TargetCanvasGeometry geom;
    const Result<QImage> canvas_res = PrepareAdjustedCanvas(source, effective_options, geom);
    if (!canvas_res.isOk()) {
        return Result<ImageConversionOutput>::err(canvas_res.error().code, canvas_res.error().detail);
    }
    const QImage& canvas = canvas_res.value();

    const PaletteInfo palette = BuildActivePaletteInfo();
    const bool is_mc_geometry = (effective_options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || effective_options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const int sample_cell_w = is_mc_geometry ? 4 : 8;
    const int grid_w = geom.chars_w * sample_cell_w;
    const int grid_h = geom.chars_h * 8;

    std::vector<RgbPixel> sample_rgb(static_cast<size_t>(grid_w * grid_h));
    if (is_mc_geometry && geom.cell_px_w == 8) {
        // Box-average each 2-pixel horizontal pair so 8-px/char display sources downsample cleanly to 4x8 MC fat pixels.
        for (int row = 0; row < grid_h; ++row) {
            const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(canvas.constScanLine(row)));
            for (int col = 0; col < grid_w; ++col) {
                const QRgb p0 = line[col * 2];
                const QRgb p1 = line[(col * 2) + 1];
                sample_rgb[static_cast<size_t>((row * grid_w) + col)] = RgbPixel {
                    static_cast<uint8_t>((qRed(p0) + qRed(p1) + 1) / 2),
                    static_cast<uint8_t>((qGreen(p0) + qGreen(p1) + 1) / 2),
                    static_cast<uint8_t>((qBlue(p0) + qBlue(p1) + 1) / 2),
                };
            }
        }
    } else {
        for (int row = 0; row < grid_h; ++row) {
            const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(canvas.constScanLine(row)));
            for (int col = 0; col < grid_w; ++col) {
                const QRgb px = line[col];
                sample_rgb[static_cast<size_t>((row * grid_w) + col)] = RgbPixel {
                    static_cast<uint8_t>(qRed(px)),
                    static_cast<uint8_t>(qGreen(px)),
                    static_cast<uint8_t>(qBlue(px)),
                };
            }
        }
    }

    if (options.colorMetric == ColorDistanceMetric::kPaletteCycle
        || options.colorMetric == ColorDistanceMetric::kNeighbor) {
        IndexedC64Image quantized;
        quantized.width = grid_w;
        quantized.height = grid_h;
        quantized.doubleWidePixels = is_mc_geometry;
        quantized.pixels.resize(sample_rgb.size());
        for (size_t pixel_index = 0U; pixel_index < sample_rgb.size(); ++pixel_index) {
            quantized.pixels[pixel_index] = FindClosestPaletteColor(sample_rgb[pixel_index], palette, ColorDistanceMetric::kPerceptualLab);
        }

        ImageConversionOptions indexed_opts = options;
        indexed_opts.scaleMode = ImageScaleMode::kOriginal;
        indexed_opts.doubleWideSourcePixels = is_mc_geometry;
        return convertIndexedToState(quantized, indexed_opts, document_name);
    }

    if (options.petsciiMode) {
        std::vector<uint8_t> rom_charset;
        if (options.customFixedCharset.size() == static_cast<size_t>(State::CHAR_BUFFER_SIZE)) {
            rom_charset = options.customFixedCharset;
        } else {
            const QString res_path = options.petsciiLowercase
                ? QStringLiteral(":/res/c64-chargen-lowercase.bin")
                : QStringLiteral(":/res/c64-chargen-uppercase.bin");
            QFile rom_file(res_path);
            if (!rom_file.open(QIODevice::ReadOnly)) {
                return Result<ImageConversionOutput>::err(
                    ErrorCode::FileOpenFailed,
                    QStringLiteral("Unable to load C64 PETSCII ROM charset '%1'").arg(res_path));
            }
            const QByteArray rom_bytes = rom_file.read(State::CHAR_BUFFER_SIZE);
            if (rom_bytes.size() < State::CHAR_BUFFER_SIZE) {
                return Result<ImageConversionOutput>::err(
                    ErrorCode::FileTooSmall,
                    QStringLiteral("Truncated C64 PETSCII ROM charset '%1'").arg(res_path));
            }
            rom_charset.assign(
                reinterpret_cast<const uint8_t*>(rom_bytes.constData()),
                reinterpret_cast<const uint8_t*>(rom_bytes.constData()) + State::CHAR_BUFFER_SIZE);
        }

        const ColorDistanceMetric effective_metric = (options.colorMetric == ColorDistanceMetric::kPaletteCycle
                                                         || options.colorMetric == ColorDistanceMetric::kNeighbor)
            ? ColorDistanceMetric::kPerceptualLab
            : options.colorMetric;

        uint8_t bg_color = static_cast<uint8_t>(options.manualBgColors[0] & 0x0FU);
        if (options.registerMode != RegisterSelectionMode::kManual) {
            std::array<uint64_t, 16> hist { };
            for (const RgbPixel& px : sample_rgb) {
                const uint8_t q = FindClosestPaletteColor(px, palette, effective_metric);
                ++hist[q];
            }
            bg_color = static_cast<uint8_t>(
                std::distance(hist.begin(), std::max_element(hist.begin(), hist.end())));
        }

        const int map_w = geom.chars_w;
        const int map_h = geom.chars_h;
        State::MapBuffer map_cells(static_cast<size_t>(map_w) * static_cast<size_t>(map_h), 0x20U);
        State::ColorMapBuffer color_cells(static_cast<size_t>(map_w) * static_cast<size_t>(map_h), 1U);

        std::array<double, 64> bg_err { };
        std::array<std::array<double, 64>, 16> fg_err { };
        for (int cy = 0; cy < map_h; ++cy) {
            for (int cx = 0; cx < map_w; ++cx) {
                for (int py = 0; py < 8; ++py) {
                    const int src_y = cy * 8 + py;
                    for (int px = 0; px < 8; ++px) {
                        const RgbPixel& src = sample_rgb[static_cast<size_t>(src_y * grid_w + cx * 8 + px)];
                        const size_t p_idx = static_cast<size_t>(py * 8 + px);
                        LabColor px_lab { };
                        const LabColor* lab_ptr = nullptr;
                        if (effective_metric == ColorDistanceMetric::kPerceptualLab) {
                            px_lab = RgbToLab(src.r, src.g, src.b);
                            lab_ptr = &px_lab;
                        }
                        bg_err[p_idx] = ComputeColorDistance(src, static_cast<int>(bg_color), palette, effective_metric, lab_ptr);
                        for (int fg = 0; fg < 16; ++fg) {
                            fg_err[static_cast<size_t>(fg)][p_idx] = ComputeColorDistance(src, fg, palette, effective_metric, lab_ptr);
                        }
                    }
                }

                double best_score = std::numeric_limits<double>::max();
                uint16_t best_glyph = 0x20U;
                uint8_t best_fg = 1U;

                for (int glyph = 0; glyph < 256; ++glyph) {
                    const uint8_t* const glyph_bytes = rom_charset.data() + static_cast<size_t>(glyph) * 8U;
                    double clear_sum = 0.0;
                    std::array<double, 16> set_sums { };
                    for (int py = 0; py < 8; ++py) {
                        const uint8_t row_bits = glyph_bytes[py];
                        const size_t row_off = static_cast<size_t>(py * 8);
                        for (int px = 0; px < 8; ++px) {
                            const size_t p_idx = row_off + static_cast<size_t>(px);
                            if ((row_bits & (0x80U >> static_cast<unsigned int>(px))) != 0U) {
                                for (size_t fg = 0U; fg < 16U; ++fg) {
                                    set_sums[fg] += fg_err[fg][p_idx];
                                }
                            } else {
                                clear_sum += bg_err[p_idx];
                            }
                        }
                    }
                    if (clear_sum >= best_score) {
                        continue;
                    }
                    for (int fg = 0; fg < 16; ++fg) {
                        const double score = clear_sum + set_sums[static_cast<size_t>(fg)];
                        if (score < best_score) {
                            best_score = score;
                            best_glyph = static_cast<uint16_t>(glyph);
                            best_fg = static_cast<uint8_t>(fg);
                        }
                    }
                }

                const size_t cell_off = static_cast<size_t>(cy) * static_cast<size_t>(map_w) + static_cast<size_t>(cx);
                map_cells[cell_off] = best_glyph;
                color_cells[cell_off] = best_fg;
            }
        }

        auto state = std::make_unique<State>();
        State::CharsetBuffer charset_buf(rom_charset.begin(), rom_charset.end());
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        if (!state->assignImportedBuffers(
                charset_buf,
                tile_colors,
                QSize(map_w, map_h),
                std::vector<State::MapBuffer> { std::move(map_cells) },
                std::vector<State::ColorMapBuffer> { std::move(color_cells) },
                props,
                std::vector<uint16_t> { },
                State::CHARACTER_MODE_HIRES)) {
            return Result<ImageConversionOutput>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to build PETSCII State"));
        }
        state->setPenColorDirect(State::PEN_BACKGROUND, bg_color);
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        if (!document_name.isEmpty()) {
            state->setLoadedFilenameDirect(document_name);
        }

        ImageConversionOutput output;
        output.state = std::move(state);
        output.stats.mapSizeChars = QSize(map_w, map_h);
        output.stats.mapSizeTiles = QSize(map_w, map_h);
        output.stats.uniqueCharsBeforeMerge = 256;
        output.stats.finalCharCount = 256;
        output.stats.charLimit = 256;
        output.stats.uniqueTilesBeforeMerge = 256;
        output.stats.finalTileCount = 256;
        output.stats.resolvedBgColors[0] = bg_color;
        return Result<ImageConversionOutput>::ok(std::move(output));
    }

    return ConvertSampleGridToState(
        sample_rgb,
        nullptr,
        geom.chars_w,
        geom.chars_h,
        sample_cell_w,
        options,
        document_name,
        palette);
}

Result<ImageConversionOutput> convertIndexedToState(
    const IndexedC64Image& indexed,
    const ImageConversionOptions& options,
    const QString& document_name)
{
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

    const bool is_mc_geometry = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const int cell_px_w = (is_mc_geometry && (indexed.doubleWidePixels || options.doubleWideSourcePixels)) ? 4 : 8;
    const int chars_w = std::max(1, (indexed.width + cell_px_w - 1) / cell_px_w);
    const int chars_h = std::max(1, (indexed.height + 7) / 8);

    const int64_t total_chars = static_cast<int64_t>(chars_w) * static_cast<int64_t>(chars_h);
    if (chars_w > kMaxOutputCharsPerAxis
        || chars_h > kMaxOutputCharsPerAxis
        || total_chars > static_cast<int64_t>(kMaxOutputTotalChars)) {
        return Result<ImageConversionOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Indexed image character grid (%1x%2) exceeds maximum bounds").arg(chars_w).arg(chars_h));
    }

    const PaletteInfo palette = BuildActivePaletteInfo();
    const int sample_cell_w = is_mc_geometry ? 4 : 8;
    const int grid_w = chars_w * sample_cell_w;
    const int grid_h = chars_h * 8;
    const uint8_t matte_color_index = static_cast<uint8_t>(options.alphaMatteColor & kColorNibbleMask);

    std::vector<uint8_t> sample_indices(static_cast<size_t>(grid_w * grid_h), matte_color_index);
    std::vector<RgbPixel> sample_rgb(static_cast<size_t>(grid_w * grid_h), palette.rgb[matte_color_index]);

    for (int row = 0; row < grid_h; ++row) {
        if (row >= indexed.height) {
            continue;
        }
        for (int col = 0; col < grid_w; ++col) {
            if (is_mc_geometry && cell_px_w == 8) {
                const int sx0 = col * 2;
                const int sx1 = (col * 2) + 1;
                const uint8_t c0 = (sx0 < indexed.width)
                    ? static_cast<uint8_t>(indexed.pixels[static_cast<size_t>((row * indexed.width) + sx0)] & kColorNibbleMask)
                    : matte_color_index;
                const uint8_t c1 = (sx1 < indexed.width)
                    ? static_cast<uint8_t>(indexed.pixels[static_cast<size_t>((row * indexed.width) + sx1)] & kColorNibbleMask)
                    : c0;
                const RgbPixel& r0 = palette.rgb[c0];
                const RgbPixel& r1 = palette.rgb[c1];
                const RgbPixel avg {
                    static_cast<uint8_t>((r0.r + r1.r + 1) / 2),
                    static_cast<uint8_t>((r0.g + r1.g + 1) / 2),
                    static_cast<uint8_t>((r0.b + r1.b + 1) / 2),
                };
                const size_t dst = static_cast<size_t>((row * grid_w) + col);
                sample_indices[dst] = (c0 == c1)
                    ? c0
                    : FindClosestPaletteColor(avg, palette, options.colorMetric);
                sample_rgb[dst] = avg;
            } else if (col < indexed.width) {
                const uint8_t color_index = static_cast<uint8_t>(
                    indexed.pixels[static_cast<size_t>((row * indexed.width) + col)] & kColorNibbleMask);
                const size_t dst = static_cast<size_t>((row * grid_w) + col);
                sample_indices[dst] = color_index;
                sample_rgb[dst] = palette.rgb[color_index];
            }
        }
    }

    return ConvertSampleGridToState(
        sample_rgb,
        &sample_indices,
        chars_w,
        chars_h,
        sample_cell_w,
        options,
        document_name,
        palette);
}

} // namespace vchar64
