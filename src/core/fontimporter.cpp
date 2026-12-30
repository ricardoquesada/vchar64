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

#include "core/fontimporter.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QChar>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QList>
#include <QPainter>
#include <QPointF>
#include <QRectF>
#include <QRgb>
#include <QSize>
#include <QString>
#include <Qt>
#include <QtGlobal>

#include "core/budgetmerger.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "state.h"

namespace {

// Sentinel weight exceeding the maximum cell count (4,096 tiles * 1,024 cells = 4,194,304)
// while staying far below INT_MAX so pinned blank slot 0 never merges away.
constexpr int kReservedBlankWeight = 100000000;
constexpr int kPreClusterTextThreshold = 512;
constexpr int kMinFontScalePercent = 50;
constexpr int kMaxFontScalePercent = 120;
constexpr int kMaxPaddingPx = 16;
constexpr int kMinPixelSize = 4;
// Upper pixel-size bound preventing float-cast-overflow UB and font-engine OOM on degenerate metrics.
constexpr int kMaxPixelSize = 4096;
constexpr int kMinSpecimenColumns = 4;
constexpr int kC64ScreenColumns = 40;
// Half-pixel tolerance prevents subpixel AA rounding at exact tile edges from flagging false clips.
constexpr qreal kClipTolerancePx = 0.5;
constexpr unsigned int kColorNibbleMask = 0x0FU;
constexpr unsigned int kMulticolorColorMask = 0x07U;
constexpr unsigned int kMulticolorBit3Flag = 0x08U;

// Returns true when `mode` is supported by the TTF font importer (all modes except ECM).
[[nodiscard]] constexpr bool IsSupportedFontMode(State::CharacterMode mode) noexcept
{
    switch (mode) {
    case State::CHARACTER_MODE_HIRES:
    case State::CHARACTER_MODE_MULTICOLOR:
    case State::CHARACTER_MODE_BITMAP_HIRES:
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return true;
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return false;
    }
    return false;
}

// Returns true when `mode` encodes 4x8 2bpp Multicolor cells.
[[nodiscard]] constexpr bool IsMulticolorFontMode(State::CharacterMode mode) noexcept
{
    return mode == State::CHARACTER_MODE_MULTICOLOR
        || mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR;
}

// Packs an 8-byte glyph into a 64-bit integer for hashing and bitwise distance evaluation.
[[nodiscard]] uint64_t PackGlyphBits(const State::CharGlyph& glyph) noexcept
{
    uint64_t bits = 0ULL;
    std::memcpy(&bits, glyph.data(), sizeof(uint64_t));
    return bits;
}

// Converts an RGB32 pixel to Rec. 601 integer luma (`0..255`), neutralizing LCD subpixel fringes.
[[nodiscard]] uint8_t ExtractRgb32Luma(QRgb pixel) noexcept
{
    const unsigned int red = static_cast<unsigned int>(qRed(pixel));
    const unsigned int green = static_cast<unsigned int>(qGreen(pixel));
    const unsigned int blue = static_cast<unsigned int>(qBlue(pixel));
    return static_cast<uint8_t>(((red * 77U) + (green * 150U) + (blue * 29U) + 128U) >> 8U);
}

// Computes the horizontal target left coordinate inside
// `[padding_left, padding_left + usable_width)` for a glyph whose tight ink
// width is `glyph_width`.
[[nodiscard]] qreal ResolveTargetLeft(
    vchar64::FontHorizontalAlignment alignment,
    int padding_left,
    int usable_width,
    qreal glyph_width) noexcept
{
    const qreal base_left = static_cast<qreal>(padding_left);
    const qreal free_space = static_cast<qreal>(usable_width) - glyph_width;
    switch (alignment) {
    case vchar64::FontHorizontalAlignment::kLeft:
        return base_left;
    case vchar64::FontHorizontalAlignment::kRight:
        return base_left + free_space;
    case vchar64::FontHorizontalAlignment::kCenter:
        return base_left + (free_space * 0.5);
    }
    return base_left + (free_space * 0.5);
}

// Computes exact sum of squared 2-bit pen-index differences across all 32 Multicolor pixel pairs.
[[nodiscard]] double ComputeTwoBppSquaredDistance(
    const State::CharGlyph& glyph_a,
    const State::CharGlyph& glyph_b,
    uint64_t bits_a,
    uint64_t bits_b) noexcept
{
    if (bits_a == bits_b) {
        return 0.0;
    }

    int squared_error = 0;
    for (size_t row = 0U; row < 8U; ++row) {
        const uint8_t byte_a = glyph_a[row];
        const uint8_t byte_b = glyph_b[row];
        if (byte_a == byte_b) {
            continue;
        }
        for (unsigned int pair = 0U; pair < 4U; ++pair) {
            const unsigned int shift = 6U - (pair * 2U);
            const int pen_a = static_cast<int>((static_cast<unsigned int>(byte_a) >> shift) & 0x03U);
            const int pen_b = static_cast<int>((static_cast<unsigned int>(byte_b) >> shift) & 0x03U);
            const int delta = pen_a - pen_b;
            squared_error += delta * delta;
        }
    }
    return static_cast<double>(squared_error);
}

// Quantizes one 8x8 grayscale cell at `(cell_x, cell_y)` into an MSB-first 1bpp C64 glyph.
[[nodiscard]] State::CharGlyph QuantizeCellOneBpp(
    const QImage& coverage,
    int cell_x,
    int cell_y,
    int threshold) noexcept
{
    State::CharGlyph glyph { };
    const int base_x = cell_x * 8;
    const int base_y = cell_y * 8;
    for (int local_y = 0; local_y < 8; ++local_y) {
        const uint8_t* const row = coverage.constScanLine(base_y + local_y) + base_x;
        uint8_t row_byte = 0U;
        for (int local_x = 0; local_x < 8; ++local_x) {
            if (static_cast<int>(row[local_x]) >= threshold) {
                const unsigned int shift = static_cast<unsigned int>(7 - local_x);
                row_byte = static_cast<uint8_t>(row_byte | static_cast<uint8_t>(1U << shift));
            }
        }
        glyph[static_cast<size_t>(local_y)] = row_byte;
    }
    return glyph;
}

// Quantizes one 4x8 grayscale cell at `(cell_x, cell_y)` into an MSB-first 2bpp C64 glyph
// using ordered cutpoints `1 <= cutpoint_1 <= cutpoint_2 <= cutpoint_3 <= 255`
// (guaranteeing coverage 0 maps to pen 00).
[[nodiscard]] State::CharGlyph QuantizeCellTwoBpp(
    const QImage& coverage,
    int cell_x,
    int cell_y,
    int cutpoint_1,
    int cutpoint_2,
    int cutpoint_3) noexcept
{
    State::CharGlyph glyph { };
    const int base_x = cell_x * 4;
    const int base_y = cell_y * 8;
    for (int local_y = 0; local_y < 8; ++local_y) {
        const uint8_t* const row = coverage.constScanLine(base_y + local_y) + base_x;
        uint8_t row_byte = 0U;
        for (int local_x = 0; local_x < 4; ++local_x) {
            const int value = static_cast<int>(row[local_x]);
            unsigned int pen = 0U;
            if (value >= cutpoint_3) {
                pen = 3U;
            } else if (value >= cutpoint_2) {
                pen = 2U;
            } else if (value >= cutpoint_1) {
                pen = 1U;
            }
            const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
            row_byte = static_cast<uint8_t>(row_byte | static_cast<uint8_t>(pen << shift));
        }
        glyph[static_cast<size_t>(local_y)] = row_byte;
    }
    return glyph;
}

// Finds the first tile index whose code point is ASCII Space (`U' '`), falling back to tile 0.
[[nodiscard]] uint16_t ResolveSpaceTileIndex(
    const std::vector<vchar64::RasterizedGlyphBitmap>& glyphs) noexcept
{
    for (size_t index = 0U; index < glyphs.size(); ++index) {
        if (glyphs[index].codePoint == U' ') {
            return static_cast<uint16_t>(index);
        }
    }
    return 0U;
}

// Resolves map dimensions in tiles for `kSpecimenGrid` or `kSingleScrollerRow`.
[[nodiscard]] QSize ResolveFontMapDimensions(
    int glyph_count,
    int tile_width_chars,
    vchar64::FontMapLayout layout) noexcept
{
    if (layout == vchar64::FontMapLayout::kSingleScrollerRow) {
        return QSize(glyph_count, 1);
    }
    const int preferred_columns = std::max(kMinSpecimenColumns, kC64ScreenColumns / tile_width_chars);
    const int columns = std::min(glyph_count, preferred_columns);
    const int rows = (glyph_count + columns - 1) / columns;
    return QSize(columns, rows);
}

// Extracts native TrueType left bearings, horizontal advances, and sparse
// kerning pairs into `result` using a kerning-enabled copy of `raster_font`.
// Disables standard and contextual ligatures on Qt >= 6.7 so ligature
// substitution cannot distort separate-tile pair deltas.
void ExtractNativeTrueTypeKerning(
    const QFont& raster_font,
    const QImage& metric_device,
    const std::vector<QString>& glyph_strings,
    const std::vector<QRectF>& glyph_rects,
    int tile_pixel_width,
    vchar64::RasterizedFontSet& result)
{
    QFont kern_font = raster_font;
    kern_font.setKerning(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    kern_font.setFeature(QFont::Tag("liga"), 0U);
    kern_font.setFeature(QFont::Tag("clig"), 0U);
#endif
    const QFontMetricsF kern_metrics(kern_font, &metric_device);

    const size_t glyph_count = glyph_strings.size();
    result.nativeLeftBearingsPx.assign(glyph_count, 0);
    result.nativeAdvancesPx.assign(glyph_count, 0);
    result.nativeKerningPairs.clear();
    result.nativePairSearchTruncated = false;

    std::vector<qreal> raw_advances(glyph_count, 0.0);
    std::vector<bool> raw_advance_valid(glyph_count, false);
    std::vector<size_t> nonblank_indices;
    nonblank_indices.reserve(std::min<size_t>(
        glyph_count,
        static_cast<size_t>(vchar64::FontKerningTable::kMaxTrueTypePairGlyphs)));

    for (size_t index = 0U; index < glyph_count; ++index) {
        const QRectF& rect = glyph_rects[index];
        if (!rect.isEmpty()) {
            if (std::isfinite(rect.left())) {
                const qreal clamped_left_bearing = std::clamp(
                    rect.left(),
                    static_cast<qreal>(-vchar64::FontKerningTable::kMaxDeltaPx),
                    static_cast<qreal>(vchar64::FontKerningTable::kMaxDeltaPx));
                result.nativeLeftBearingsPx[index] = qRound(clamped_left_bearing);
            }
            if (static_cast<int>(nonblank_indices.size())
                < vchar64::FontKerningTable::kMaxTrueTypePairGlyphs) {
                nonblank_indices.push_back(index);
            } else {
                result.nativePairSearchTruncated = true;
            }
        }

        const qreal raw_advance = kern_metrics.horizontalAdvance(glyph_strings[index]);
        if (std::isfinite(raw_advance)) {
            raw_advances[index] = raw_advance;
            raw_advance_valid[index] = true;
            const qreal clamped_advance = std::clamp(
                raw_advance,
                qreal { 0.0 },
                static_cast<qreal>(vchar64::FontKerningTable::kMaxAdvancePx));
            result.nativeAdvancesPx[index] = qRound(clamped_advance);
        } else {
            result.nativeAdvancesPx[index] = std::clamp(
                tile_pixel_width,
                1,
                vchar64::FontKerningTable::kMaxAdvancePx);
        }
    }

    // Compute pair deltas from unrounded qreal single-glyph advances so double
    // rounding cannot introduce spurious +/-1 px errors.
    for (const size_t left_index : nonblank_indices) {
        if (!raw_advance_valid[left_index]) {
            continue;
        }
        const QString& left_string = glyph_strings[left_index];
        const qreal left_advance = raw_advances[left_index];
        for (const size_t right_index : nonblank_indices) {
            if (!raw_advance_valid[right_index]) {
                continue;
            }
            const qreal right_advance = raw_advances[right_index];
            const qreal pair_advance = kern_metrics.horizontalAdvance(left_string + glyph_strings[right_index]);
            if (!std::isfinite(pair_advance)) {
                continue;
            }
            const qreal raw_delta = pair_advance - left_advance - right_advance;
            if (!std::isfinite(raw_delta)) {
                continue;
            }
            const qreal clamped_delta = std::clamp(
                raw_delta,
                static_cast<qreal>(-vchar64::FontKerningTable::kMaxDeltaPx),
                static_cast<qreal>(vchar64::FontKerningTable::kMaxDeltaPx));
            const int rounded_delta = qRound(clamped_delta);
            if (rounded_delta != 0) {
                result.nativeKerningPairs.push_back(vchar64::KerningPair {
                    static_cast<uint16_t>(left_index),
                    static_cast<uint16_t>(right_index),
                    static_cast<int16_t>(rounded_delta) });
            }
        }
    }
}

} // namespace

namespace vchar64 {

QString fontPresetCharacters(FontCharacterPreset preset)
{
    switch (preset) {
    case FontCharacterPreset::kUppercaseAZ:
        return QStringLiteral(" ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    case FontCharacterPreset::kAlphanumeric:
        return QStringLiteral(" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?-:'\"()");
    case FontCharacterPreset::kC64ScreenCodes:
        return QStringLiteral(
            "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_"
            " !\"#$%&'()*+,-./0123456789:;<=>?");
    case FontCharacterPreset::kPrintableAscii: {
        QString printable;
        printable.reserve(95);
        for (char16_t code_point = 0x20U; code_point <= 0x7EU; ++code_point) {
            printable.append(QChar(code_point));
        }
        return printable;
    }
    case FontCharacterPreset::kCustom:
        return QString();
    }
    return QString();
}

Result<RasterizedFontSet> rasterizeFontGlyphs(
    const QFont& base_font,
    const FontImportOptions& options)
{
    if (!IsSupportedFontMode(options.characterMode)) {
        return Result<RasterizedFontSet>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("Extended Color Mode is not supported by TTF font import"));
    }

    const QList<uint> raw_code_points = options.characters.toUcs4();
    if (raw_code_points.isEmpty()) {
        return Result<RasterizedFontSet>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Character set must contain at least one character"));
    }

    const int max_allowed_tiles = State::maxAllowedTiles(options.characterMode);
    const int glyph_count = static_cast<int>(
        std::min<qsizetype>(raw_code_points.size(), static_cast<qsizetype>(max_allowed_tiles)));

    std::vector<char32_t> code_points;
    std::vector<QString> glyph_strings;
    code_points.reserve(static_cast<size_t>(glyph_count));
    glyph_strings.reserve(static_cast<size_t>(glyph_count));
    for (int index = 0; index < glyph_count; ++index) {
        const char32_t code_point = static_cast<char32_t>(raw_code_points[static_cast<qsizetype>(index)]);
        code_points.push_back(code_point);
        glyph_strings.push_back(QString::fromUcs4(&code_point, 1));
    }

    const bool is_multicolor = IsMulticolorFontMode(options.characterMode);
    const int cell_pixel_width = is_multicolor ? 4 : 8;
    const int tile_height_chars = std::clamp(options.tileHeightChars, 1, State::MAX_TILE_HEIGHT);
    const int manual_tile_width_chars = std::clamp(options.manualTileWidthChars, 1, State::MAX_TILE_WIDTH);
    const int scale_percent = std::clamp(options.fontScalePercent, kMinFontScalePercent, kMaxFontScalePercent);
    const int padding_px = std::clamp(options.paddingPx, 0, kMaxPaddingPx);

    const int tile_pixel_height = tile_height_chars * 8;
    const int effective_padding_y = std::clamp(padding_px, 0, std::max(0, tile_pixel_height - 1));
    const int padding_top = effective_padding_y / 2;
    const int usable_height = std::max(1, tile_pixel_height - effective_padding_y);
    const int antialias_halo_px = options.antialias ? 1 : 0;

    QFont font = base_font;
    font.setKerning(false);
    const QFont::StyleStrategy style_strategy = options.antialias
        ? QFont::PreferAntialias
        : static_cast<QFont::StyleStrategy>(QFont::NoAntialias | QFont::PreferMatch);
    font.setStyleStrategy(style_strategy);

    // Measure metrics against an offscreen RGB32 QImage so QFontMetricsF matches
    // the raster paint device, DPI, and hinting of QPainter(&scratch) on HiDPI screens.
    const QImage metric_device(1, 1, QImage::Format_RGB32);

    // Pass 1: Measure the collective vertical ink span at a trial pixel size so
    // font leading and unused descenders do not waste vertical tile resolution.
    const int trial_pixel_size = std::max(8, usable_height);
    font.setPixelSize(trial_pixel_size);
    const QFontMetricsF trial_metrics(font, &metric_device);

    bool has_trial_ink = false;
    qreal trial_min_top = std::numeric_limits<qreal>::max();
    qreal trial_max_bottom = std::numeric_limits<qreal>::lowest();
    for (const QString& glyph_string : glyph_strings) {
        const QRectF rect = trial_metrics.tightBoundingRect(glyph_string);
        if (rect.isEmpty()
            || !std::isfinite(rect.top())
            || !std::isfinite(rect.bottom())) {
            continue;
        }
        has_trial_ink = true;
        trial_min_top = std::min(trial_min_top, rect.top());
        trial_max_bottom = std::max(trial_max_bottom, rect.bottom());
    }

    // Fall back to a finite pixel size when all glyphs are blank or report non-finite bounds,
    // and clamp scaled metrics to [kMinPixelSize, kMaxPixelSize] before qRound() to avoid UB.
    const qreal fallback_px = static_cast<qreal>(usable_height) * (static_cast<qreal>(scale_percent) / 100.0);
    int resolved_pixel_size = std::clamp(qRound(fallback_px), kMinPixelSize, kMaxPixelSize);
    if (has_trial_ink && (trial_max_bottom - trial_min_top) > 0.0) {
        const qreal ink_span = trial_max_bottom - trial_min_top;
        const qreal target_span = static_cast<qreal>(std::max(1, usable_height - antialias_halo_px));
        const qreal scaled = static_cast<qreal>(trial_pixel_size)
            * (target_span / ink_span)
            * (static_cast<qreal>(scale_percent) / 100.0);
        if (std::isfinite(scaled)) {
            const qreal clamped_scaled = std::clamp(
                scaled,
                static_cast<qreal>(kMinPixelSize),
                static_cast<qreal>(kMaxPixelSize));
            resolved_pixel_size = std::clamp(qRound(clamped_scaled), kMinPixelSize, kMaxPixelSize);
        }
    }

    // Pass 2: Re-measure exact vertical span and maximum horizontal ink width at the
    // calibrated pixel size to resolve auto tile width and shared baseline.
    font.setPixelSize(resolved_pixel_size);
    const QFontMetricsF final_metrics(font, &metric_device);

    std::vector<QRectF> glyph_rects(static_cast<size_t>(glyph_count));
    bool has_final_ink = false;
    qreal final_min_top = std::numeric_limits<qreal>::max();
    qreal final_max_bottom = std::numeric_limits<qreal>::lowest();
    qreal max_ink_width = 0.0;
    for (int index = 0; index < glyph_count; ++index) {
        const QRectF rect = final_metrics.tightBoundingRect(glyph_strings[static_cast<size_t>(index)]);
        if (rect.isEmpty()
            || !std::isfinite(rect.left())
            || !std::isfinite(rect.top())
            || !std::isfinite(rect.width())
            || !std::isfinite(rect.height())) {
            continue;
        }
        glyph_rects[static_cast<size_t>(index)] = rect;
        has_final_ink = true;
        final_min_top = std::min(final_min_top, rect.top());
        final_max_bottom = std::max(final_max_bottom, rect.bottom());
        max_ink_width = std::max(max_ink_width, rect.width());
    }

    int auto_tile_width_chars = 1;
    if (has_final_ink && std::isfinite(max_ink_width)) {
        const qreal clamped_ink_width = std::clamp(
            max_ink_width,
            qreal { 0.0 },
            static_cast<qreal>(State::MAX_TILE_WIDTH * 8));
        const int required_display_width = static_cast<int>(std::ceil(clamped_ink_width))
            + antialias_halo_px + padding_px;
        auto_tile_width_chars = std::clamp((required_display_width + 7) / 8, 1, State::MAX_TILE_WIDTH);
    }

    const int tile_width_chars = options.autoTileWidth ? auto_tile_width_chars : manual_tile_width_chars;
    const int tile_pixel_width = tile_width_chars * 8;
    const int effective_padding_x = std::clamp(padding_px, 0, std::max(0, tile_pixel_width - 1));
    const int padding_left = effective_padding_x / 2;
    const int usable_width = std::max(1, tile_pixel_width - effective_padding_x);

    const qreal baseline_y = has_final_ink
        ? (static_cast<qreal>(padding_top)
              + ((static_cast<qreal>(usable_height) - (final_max_bottom - final_min_top)) * 0.5)
              - final_min_top)
        : (static_cast<qreal>(padding_top) + (static_cast<qreal>(usable_height) * 0.5));

    // Render onto a single reusable display-resolution RGB32 surface to avoid platform
    // QPainter-on-Grayscale8 slow paths and CoreText smoothing quirks.
    QImage scratch(tile_pixel_width, tile_pixel_height, QImage::Format_RGB32);
    if (scratch.isNull()) {
        return Result<RasterizedFontSet>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to allocate font rasterization scratch image"));
    }

    const int output_width = tile_width_chars * cell_pixel_width;

    RasterizedFontSet result;
    result.tileWidthChars = tile_width_chars;
    result.tileHeightChars = tile_height_chars;
    result.cellPixelWidth = cell_pixel_width;
    result.autoTileWidthChars = auto_tile_width_chars;
    result.glyphs.reserve(static_cast<size_t>(glyph_count));

    for (int index = 0; index < glyph_count; ++index) {
        QImage coverage(output_width, tile_pixel_height, QImage::Format_Grayscale8);
        if (coverage.isNull()) {
            return Result<RasterizedFontSet>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to allocate glyph coverage bitmap"));
        }

        const QRectF& rect = glyph_rects[static_cast<size_t>(index)];
        if (rect.isEmpty()) {
            coverage.fill(0);
            result.glyphs.push_back(RasterizedGlyphBitmap {
                code_points[static_cast<size_t>(index)],
                std::move(coverage),
                false,
            });
            continue;
        }

        const qreal target_left = ResolveTargetLeft(options.alignment, padding_left, usable_width, rect.width());
        const qreal origin_x = target_left - rect.left();
        const qreal rendered_left = target_left;
        const qreal rendered_right = target_left + rect.width();
        const qreal rendered_top = baseline_y + rect.top();
        const qreal rendered_bottom = baseline_y + rect.bottom();
        const bool clipped = (rendered_left < -kClipTolerancePx)
            || (rendered_top < -kClipTolerancePx)
            || (rendered_right > static_cast<qreal>(tile_pixel_width) + kClipTolerancePx)
            || (rendered_bottom > static_cast<qreal>(tile_pixel_height) + kClipTolerancePx);

        scratch.fill(0xFF000000U);
        {
            QPainter painter(&scratch);
            painter.setRenderHint(QPainter::TextAntialiasing, options.antialias);
            painter.setFont(font);
            painter.setPen(Qt::white);
            painter.drawText(QPointF(origin_x, baseline_y), glyph_strings[static_cast<size_t>(index)]);
        }

        for (int y = 0; y < tile_pixel_height; ++y) {
            const QRgb* const source_line = static_cast<const QRgb*>(static_cast<const void*>(scratch.constScanLine(y)));
            uint8_t* const dest_line = coverage.scanLine(y);
            if (!is_multicolor) {
                for (int x = 0; x < tile_pixel_width; ++x) {
                    dest_line[x] = ExtractRgb32Luma(source_line[x]);
                }
            } else {
                // Horizontal 2:1 box-average with +1 rounding so 1 px stems stay visible under NoAntialias.
                for (int pixel_pair_x = 0; pixel_pair_x < output_width; ++pixel_pair_x) {
                    const unsigned int left_luma = ExtractRgb32Luma(source_line[pixel_pair_x * 2]);
                    const unsigned int right_luma = ExtractRgb32Luma(source_line[(pixel_pair_x * 2) + 1]);
                    dest_line[pixel_pair_x] = static_cast<uint8_t>((left_luma + right_luma + 1U) / 2U);
                }
            }
        }

        if (clipped) {
            ++result.clippedGlyphCount;
        }
        result.glyphs.push_back(RasterizedGlyphBitmap {
            code_points[static_cast<size_t>(index)],
            std::move(coverage),
            clipped,
        });
    }

    if (options.kerningAlgorithm == FontKerningAlgorithm::kTrueType) {
        ExtractNativeTrueTypeKerning(
            font,
            metric_device,
            glyph_strings,
            glyph_rects,
            tile_pixel_width,
            result);
    }

    return Result<RasterizedFontSet>::ok(std::move(result));
}

Result<FontImportOutput> convertRasterizedFontToState(
    const RasterizedFontSet& rasterized,
    const FontImportOptions& options)
{
    if (!IsSupportedFontMode(options.characterMode)) {
        return Result<FontImportOutput>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("Extended Color Mode is not supported by TTF font import"));
    }

    const bool is_text_multicolor = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR);
    const bool is_bitmap_hires = (options.characterMode == State::CHARACTER_MODE_BITMAP_HIRES);
    const bool is_bitmap_multicolor = (options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_bitmap = is_bitmap_hires || is_bitmap_multicolor;
    const bool is_multicolor = is_text_multicolor || is_bitmap_multicolor;
    const int expected_cell_pixel_width = is_multicolor ? 4 : 8;
    const int max_allowed_tiles = State::maxAllowedTiles(options.characterMode);
    const int char_limit = State::maxChars(options.characterMode);

    if (rasterized.glyphs.empty()
        || rasterized.glyphs.size() > static_cast<size_t>(max_allowed_tiles)) {
        return Result<FontImportOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Glyph count (%1) out of allowed tile range [1..%2]")
                .arg(rasterized.glyphs.size())
                .arg(max_allowed_tiles));
    }

    const int tile_width = rasterized.tileWidthChars;
    const int tile_height = rasterized.tileHeightChars;
    if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT) {
        return Result<FontImportOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Tile dimensions (%1x%2) out of range [1..%3]")
                .arg(tile_width)
                .arg(tile_height)
                .arg(State::MAX_TILE_WIDTH));
    }

    if (rasterized.cellPixelWidth != expected_cell_pixel_width) {
        return Result<FontImportOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Rasterized cell pixel width (%1) does not match mode requirement (%2)")
                .arg(rasterized.cellPixelWidth)
                .arg(expected_cell_pixel_width));
    }

    const int expected_image_width = tile_width * expected_cell_pixel_width;
    const int expected_image_height = tile_height * 8;
    for (size_t index = 0U; index < rasterized.glyphs.size(); ++index) {
        const QImage& coverage = rasterized.glyphs[index].coverage;
        if (coverage.isNull()
            || coverage.format() != QImage::Format_Grayscale8
            || coverage.width() != expected_image_width
            || coverage.height() != expected_image_height) {
            return Result<FontImportOutput>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Glyph %1 bitmap must be non-null Format_Grayscale8 of size %2x%3")
                    .arg(index)
                    .arg(expected_image_width)
                    .arg(expected_image_height));
        }
    }

    const int threshold = std::clamp(options.threshold, 1, 255);
    // Clamp cutpoint_1 to at least 1 so threshold == 1 (threshold / 2 == 0) never maps
    // zero-coverage background pixels to pen 01.
    const int cutpoint_1 = std::max(1, threshold / 2);
    const int cutpoint_2 = std::max(cutpoint_1, threshold);
    const int cutpoint_3 = std::max(cutpoint_2, threshold + ((255 - threshold) / 2));

    const int glyph_count = static_cast<int>(rasterized.glyphs.size());
    const int tile_area = tile_width * tile_height;

    std::vector<State::CharGlyph> unique_glyphs;
    std::vector<uint64_t> packed_bits;
    std::vector<int> weights;
    std::unordered_map<uint64_t, int> glyph_to_id;
    glyph_to_id.reserve(is_bitmap ? 1024U : 512U);

    // Pin blank glyph (0x00 * 8) at slot 0 with sentinel weight so empty cells always share
    // index 0 and never merge away during force-fit budget reduction.
    unique_glyphs.push_back(State::CharGlyph { });
    packed_bits.push_back(0ULL);
    weights.push_back(kReservedBlankWeight);
    glyph_to_id.emplace(0ULL, 0);

    std::vector<int> tile_cell_glyph_ids(
        static_cast<size_t>(glyph_count) * static_cast<size_t>(tile_area),
        0);

    for (int tile_index = 0; tile_index < glyph_count; ++tile_index) {
        const QImage& coverage = rasterized.glyphs[static_cast<size_t>(tile_index)].coverage;
        const size_t tile_base = static_cast<size_t>(tile_index) * static_cast<size_t>(tile_area);
        for (int cell_y = 0; cell_y < tile_height; ++cell_y) {
            for (int cell_x = 0; cell_x < tile_width; ++cell_x) {
                const State::CharGlyph cell_glyph = is_multicolor
                    ? QuantizeCellTwoBpp(coverage, cell_x, cell_y, cutpoint_1, cutpoint_2, cutpoint_3)
                    : QuantizeCellOneBpp(coverage, cell_x, cell_y, threshold);
                const uint64_t key = PackGlyphBits(cell_glyph);

                int glyph_id = 0;
                const auto found = glyph_to_id.find(key);
                if (found != glyph_to_id.end()) {
                    glyph_id = found->second;
                } else {
                    glyph_id = static_cast<int>(unique_glyphs.size());
                    glyph_to_id.emplace(key, glyph_id);
                    unique_glyphs.push_back(cell_glyph);
                    packed_bits.push_back(key);
                    weights.push_back(0);
                }

                if (weights[static_cast<size_t>(glyph_id)] < kReservedBlankWeight) {
                    ++weights[static_cast<size_t>(glyph_id)];
                }
                const size_t sub_index = static_cast<size_t>((cell_y * tile_width) + cell_x);
                tile_cell_glyph_ids[tile_base + sub_index] = glyph_id;
            }
        }
    }

    const int unique_count = static_cast<int>(unique_glyphs.size());
    FontImportStats stats;
    stats.tileSizeChars = QSize(tile_width, tile_height);
    stats.glyphCount = glyph_count;
    stats.autoTileWidthChars = rasterized.autoTileWidthChars;
    stats.clippedGlyphCount = rasterized.clippedGlyphCount;
    stats.uniqueCharsBeforeMerge = unique_count;
    stats.charLimit = char_limit;

    State::CharsetBuffer charset;
    std::vector<uint16_t> tile_table(tile_cell_glyph_ids.size(), 0U);

    if (unique_count <= char_limit) {
        stats.finalCharCount = unique_count;
        charset = State::makeDefaultCharsetBuffer(is_bitmap ? std::max(1, unique_count) : 256);
        for (int glyph_id = 0; glyph_id < unique_count; ++glyph_id) {
            std::copy_n(
                unique_glyphs[static_cast<size_t>(glyph_id)].data(),
                8U,
                charset.data() + (static_cast<size_t>(glyph_id) * 8U));
        }
        for (size_t index = 0U; index < tile_cell_glyph_ids.size(); ++index) {
            tile_table[index] = static_cast<uint16_t>(tile_cell_glyph_ids[index]);
        }
    } else if (!options.forceFitCharLimit) {
        // Keep the preview State valid by clamping excess glyph refs to `char_limit - 1`.
        // The UI uses `exceededCharLimit` to disable the Import button until resolved.
        stats.exceededCharLimit = true;
        stats.finalCharCount = char_limit;
        charset = State::makeDefaultCharsetBuffer(is_bitmap ? char_limit : 256);
        for (int glyph_id = 0; glyph_id < char_limit; ++glyph_id) {
            std::copy_n(
                unique_glyphs[static_cast<size_t>(glyph_id)].data(),
                8U,
                charset.data() + (static_cast<size_t>(glyph_id) * 8U));
        }
        const int max_valid_glyph_id = char_limit - 1;
        for (size_t index = 0U; index < tile_cell_glyph_ids.size(); ++index) {
            tile_table[index] = static_cast<uint16_t>(
                std::min(tile_cell_glyph_ids[index], max_valid_glyph_id));
        }
    } else {
        // Bitmap mode pre-clusters directly at char_limit (4,096) to avoid O(4096^2) hierarchical merging.
        const int pre_cluster_threshold = is_bitmap
            ? char_limit
            : kPreClusterTextThreshold;
        std::vector<int> survivors;
        std::vector<int> glyph_id_remap;
        if (!is_multicolor) {
            glyph_id_remap = mergeItemsToBudget(
                weights,
                pre_cluster_threshold,
                char_limit,
                [&](int lhs, int rhs) -> double {
                    return static_cast<double>(
                        std::popcount(packed_bits[static_cast<size_t>(lhs)] ^ packed_bits[static_cast<size_t>(rhs)]));
                },
                survivors);
        } else {
            glyph_id_remap = mergeItemsToBudget(
                weights,
                pre_cluster_threshold,
                char_limit,
                [&](int lhs, int rhs) -> double {
                    return ComputeTwoBppSquaredDistance(
                        unique_glyphs[static_cast<size_t>(lhs)],
                        unique_glyphs[static_cast<size_t>(rhs)],
                        packed_bits[static_cast<size_t>(lhs)],
                        packed_bits[static_cast<size_t>(rhs)]);
                },
                survivors,
                [&](int lhs, int rhs) -> double {
                    return vchar64::ComputeTwoBppLowerBound(
                        packed_bits[static_cast<size_t>(lhs)],
                        packed_bits[static_cast<size_t>(rhs)]);
                });
        }

        const int final_count = static_cast<int>(survivors.size());
        stats.finalCharCount = final_count;
        stats.mergedCharsCount = unique_count - final_count;
        charset = State::makeDefaultCharsetBuffer(is_bitmap ? std::max(1, final_count) : 256);
        for (int slot = 0; slot < final_count; ++slot) {
            const int original_glyph_id = survivors[static_cast<size_t>(slot)];
            std::copy_n(
                unique_glyphs[static_cast<size_t>(original_glyph_id)].data(),
                8U,
                charset.data() + (static_cast<size_t>(slot) * 8U));
        }
        for (size_t index = 0U; index < tile_cell_glyph_ids.size(); ++index) {
            tile_table[index] = static_cast<uint16_t>(
                glyph_id_remap[static_cast<size_t>(tile_cell_glyph_ids[index])]);
        }
    }

    const QSize map_size = ResolveFontMapDimensions(glyph_count, tile_width, options.mapLayout);
    stats.mapSizeTiles = map_size;

    const size_t total_map_cells = static_cast<size_t>(map_size.width()) * static_cast<size_t>(map_size.height());
    const uint16_t space_tile_index = ResolveSpaceTileIndex(rasterized.glyphs);
    State::MapBuffer map_cells(total_map_cells, space_tile_index);
    for (int index = 0; index < glyph_count; ++index) {
        map_cells[static_cast<size_t>(index)] = static_cast<uint16_t>(index);
    }

    const uint8_t background_color = static_cast<uint8_t>(options.backgroundColor & kColorNibbleMask);
    const uint8_t foreground_color = static_cast<uint8_t>(options.foregroundColor & kColorNibbleMask);
    const uint8_t multicolor1_color = static_cast<uint8_t>(options.multicolor1Color & kColorNibbleMask);
    const uint8_t multicolor2_color = static_cast<uint8_t>(options.multicolor2Color & kColorNibbleMask);

    const uint8_t pen_background = background_color;
    const uint8_t pen_multicolor1 = is_bitmap_hires ? foreground_color : multicolor1_color;
    const uint8_t pen_multicolor2 = is_bitmap_hires ? background_color : multicolor2_color;
    const uint8_t pen_foreground = is_text_multicolor
        ? static_cast<uint8_t>((foreground_color & kMulticolorColorMask) | kMulticolorBit3Flag)
        : foreground_color;

    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    std::fill_n(tile_colors.begin(), static_cast<size_t>(glyph_count), pen_foreground);
    State::ColorMapBuffer color_cells(total_map_cells, pen_foreground);

    State::TileScreenColorsBuffer tile_screen_colors;
    std::vector<State::ScreenColorMapBuffer> screen_color_maps;
    if (is_bitmap) {
        const uint8_t packed_screen_color = is_bitmap_hires
            ? State::packScreenColor(foreground_color, background_color)
            : State::packScreenColor(multicolor1_color, multicolor2_color);
        tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles);
        std::fill_n(tile_screen_colors.begin(), static_cast<size_t>(glyph_count), packed_screen_color);
        screen_color_maps.emplace_back(total_map_cells, packed_screen_color);
    }

    State::TileProperties tile_properties;
    tile_properties.size = QSize(tile_width, tile_height);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_properties.tileCount = glyph_count;

    std::vector<State::MapBuffer> maps;
    maps.push_back(std::move(map_cells));
    std::vector<State::ColorMapBuffer> color_maps;
    color_maps.push_back(std::move(color_cells));

    // Commit atomically into a fresh State whose filenames stay empty so Save As
    // and session restore never reference a .ttf/.otf source path.
    auto state = std::make_unique<State>();
    if (!state->assignImportedBuffers(
            charset,
            tile_colors,
            map_size,
            std::move(maps),
            std::move(color_maps),
            tile_properties,
            std::move(tile_table),
            options.characterMode,
            std::move(tile_screen_colors),
            std::move(screen_color_maps))) {
        return Result<FontImportOutput>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit imported font buffers into State"));
    }

    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state->setPenColorDirect(State::PEN_BACKGROUND, pen_background);
    state->setPenColorDirect(State::PEN_MULTICOLOR1, pen_multicolor1);
    state->setPenColorDirect(State::PEN_MULTICOLOR2, pen_multicolor2);
    state->setPenColorDirect(State::PEN_FOREGROUND, pen_foreground);

    // Run optical kerning after pen setup so shouldBeDisplayedInMulticolor2()
    // reads the committed Text Multicolor foreground color bit 3.
    std::vector<char32_t> code_points;
    code_points.reserve(static_cast<size_t>(glyph_count));
    for (const RasterizedGlyphBitmap& glyph : rasterized.glyphs) {
        code_points.push_back(glyph.codePoint);
    }

    const int tile_pixel_width = tile_width * 8;
    const size_t glyph_count_size = static_cast<size_t>(glyph_count);
    const bool apply_truetype_override = (options.kerningAlgorithm == FontKerningAlgorithm::kTrueType)
        && (rasterized.nativeAdvancesPx.size() == glyph_count_size);
    const bool is_eight_px_grid = (options.kerningGridAlignment != FontKerningGridAlignment::kPixel);

    OpticalKerningOptions optical_options;
    optical_options.trackingPx = std::clamp(options.paddingPx, 0, FontKerningTable::kMaxTrackingPx);
    optical_options.gridAlignment = options.kerningGridAlignment;
    // Skip optical pairwise fitting in TrueType pixel-aligned mode where native
    // shaping replaces advances and pairs. Keep optical pairs when an 8px grid
    // alignment is active so native kerning deltas clamp against the selected
    // Bitmap or Char-Cell collision floor.
    optical_options.computePairs = !apply_truetype_override || is_eight_px_grid;
    OpticalKerningResult optical_result = computeOpticalFontKerning(*state, optical_options, &code_points);

    FontKerningTable kerning_table = std::move(optical_result.table);
    bool pair_search_truncated = optical_result.pairSearchTruncated;

    if (apply_truetype_override) {
        const std::vector<uint16_t>& committed_tile_table = state->tileTable();
        const size_t tile_area_size = static_cast<size_t>(tile_area);
        const bool has_left_bearings = (rasterized.nativeLeftBearingsPx.size() == glyph_count_size);

        if (!is_eight_px_grid) {
            for (size_t index = 0U; index < glyph_count_size; ++index) {
                const size_t tile_base = index * tile_area_size;
                // Check pinned blank glyph slot 0U instead of leftMargin == 0 so non-blank
                // italic glyphs touching x == 0 still apply 0 - native_left_bearing.
                bool tile_is_blank = true;
                for (size_t cell_offset = 0U; cell_offset < tile_area_size; ++cell_offset) {
                    if (committed_tile_table[tile_base + cell_offset] != 0U) {
                        tile_is_blank = false;
                        break;
                    }
                }

                if (tile_is_blank) {
                    kerning_table.glyphs[index].leftMargin = 0;
                } else {
                    const int optical_ink_min_x = static_cast<int>(kerning_table.glyphs[index].leftMargin);
                    int native_left_bearing = has_left_bearings ? rasterized.nativeLeftBearingsPx[index] : 0;
                    native_left_bearing = std::clamp(
                        native_left_bearing,
                        -FontKerningTable::kMaxAdvancePx,
                        FontKerningTable::kMaxAdvancePx);
                    if (is_multicolor && ((native_left_bearing % 2) != 0)) {
                        // Snap odd bearings consistently toward +infinity so flooring
                        // `leftMargin = optical_ink_min_x - native_left_bearing` shifts
                        // both positive and negative odd bearings in the same direction
                        // and preserves inter-glyph spacing on the 2px Multicolor grid.
                        ++native_left_bearing;
                    }
                    int clamped_left_margin = std::clamp(
                        optical_ink_min_x - native_left_bearing,
                        -tile_pixel_width,
                        tile_pixel_width);
                    if (is_multicolor && ((clamped_left_margin % 2) != 0)) {
                        --clamped_left_margin;
                    }
                    kerning_table.glyphs[index].leftMargin = static_cast<int16_t>(clamped_left_margin);
                }

                int clamped_advance = std::clamp(
                    rasterized.nativeAdvancesPx[index],
                    is_multicolor ? 2 : 1,
                    FontKerningTable::kMaxAdvancePx);
                if (is_multicolor && ((clamped_advance % 2) != 0)) {
                    clamped_advance = std::min(FontKerningTable::kMaxAdvancePx, clamped_advance + 1);
                }
                kerning_table.glyphs[index].advanceWidth = static_cast<uint16_t>(clamped_advance);
            }

            if (!is_multicolor) {
                kerning_table.pairs = rasterized.nativeKerningPairs;
            } else {
                std::vector<KerningPair> snapped_pairs;
                snapped_pairs.reserve(rasterized.nativeKerningPairs.size());
                for (const KerningPair& pair : rasterized.nativeKerningPairs) {
                    // Truncate pair deltas toward zero by 2px so Multicolor kerning
                    // stays aligned on 2px boundaries without over-tucking.
                    const int snapped_delta = (static_cast<int>(pair.deltaPx) / 2) * 2;
                    if (snapped_delta == 0) {
                        continue;
                    }
                    snapped_pairs.push_back(KerningPair {
                        pair.leftTile,
                        pair.rightTile,
                        static_cast<int16_t>(snapped_delta) });
                }
                kerning_table.pairs = std::move(snapped_pairs);
            }
        } else {
            // Preserve the optical 8px-aligned table as the collision-safe floor so
            // every metric stays an exact multiple of 8px and never violates the
            // active Bitmap or Char-Cell clearance constraint.
            const FontKerningTable safe_optical_table = kerning_table;
            std::vector<bool> tile_is_blank(glyph_count_size, true);

            for (size_t index = 0U; index < glyph_count_size; ++index) {
                const size_t tile_base = index * tile_area_size;
                for (size_t cell_offset = 0U; cell_offset < tile_area_size; ++cell_offset) {
                    if (committed_tile_table[tile_base + cell_offset] != 0U) {
                        tile_is_blank[index] = false;
                        break;
                    }
                }

                const int native_advance = std::clamp(
                    rasterized.nativeAdvancesPx[index],
                    0,
                    FontKerningTable::kMaxAdvancePx);
                const int snapped_native_advance = std::clamp(
                    ((native_advance + 4) / 8) * 8,
                    8,
                    FontKerningTable::kMaxAdvancePx);

                if (tile_is_blank[index]) {
                    kerning_table.glyphs[index].leftMargin = 0;
                    kerning_table.glyphs[index].advanceWidth = static_cast<uint16_t>(snapped_native_advance);
                } else {
                    kerning_table.glyphs[index].leftMargin = safe_optical_table.glyphs[index].leftMargin;
                    const int safe_advance = static_cast<int>(safe_optical_table.glyphs[index].advanceWidth);
                    kerning_table.glyphs[index].advanceWidth = static_cast<uint16_t>(
                        std::max(snapped_native_advance, safe_advance));
                }
            }

            std::vector<KerningPair> snapped_pairs;
            snapped_pairs.reserve(rasterized.nativeKerningPairs.size());
            for (const KerningPair& pair : rasterized.nativeKerningPairs) {
                if (static_cast<size_t>(pair.leftTile) >= glyph_count_size
                    || static_cast<size_t>(pair.rightTile) >= glyph_count_size) {
                    continue;
                }
                int snapped_delta = (static_cast<int>(pair.deltaPx) / 8) * 8;
                if (snapped_delta == 0) {
                    continue;
                }
                if (snapped_delta < 0) {
                    if (tile_is_blank[static_cast<size_t>(pair.leftTile)]
                        || tile_is_blank[static_cast<size_t>(pair.rightTile)]) {
                        continue;
                    }
                    const int safe_optical_advance = static_cast<int>(
                        safe_optical_table.glyphs[static_cast<size_t>(pair.leftTile)].advanceWidth);
                    const int safe_optical_delta = static_cast<int>(
                        safe_optical_table.pairDelta(pair.leftTile, pair.rightTile));
                    const int safe_min_x = safe_optical_advance + safe_optical_delta;
                    const int final_advance = static_cast<int>(
                        kerning_table.glyphs[static_cast<size_t>(pair.leftTile)].advanceWidth);
                    const int min_safe_delta = std::min(0, safe_min_x - final_advance);
                    snapped_delta = std::max(snapped_delta, min_safe_delta);
                }
                if (snapped_delta != 0) {
                    snapped_pairs.push_back(KerningPair {
                        pair.leftTile,
                        pair.rightTile,
                        static_cast<int16_t>(snapped_delta) });
                }
            }
            kerning_table.pairs = std::move(snapped_pairs);
        }

        kerning_table.normalize(glyph_count, tile_pixel_width);
        pair_search_truncated = rasterized.nativePairSearchTruncated;
    }

    state->setFontKerningDirect(kerning_table);
    stats.kerningGlyphCount = static_cast<int>(state->fontKerning().glyphs.size());
    stats.kerningPairCount = static_cast<int>(state->fontKerning().pairs.size());
    stats.kerningPairSearchTruncated = pair_search_truncated;

    State::ExportProperties export_properties = state->exportProperties();
    export_properties.features = static_cast<uint16_t>(
        static_cast<unsigned int>(State::EXPORT_FEATURE_CHARSET)
        | static_cast<unsigned int>(State::EXPORT_FEATURE_TILES)
        | static_cast<unsigned int>(State::EXPORT_FEATURE_MAP)
        | static_cast<unsigned int>(State::EXPORT_FEATURE_KERNING)
        | (is_bitmap ? static_cast<unsigned int>(State::EXPORT_FEATURE_SCREEN_COLORS) : 0U));
    state->setExportPropertiesDirect(export_properties);
    state->clearUndoStack();

    FontImportOutput output;
    output.state = std::move(state);
    output.stats = stats;
    return Result<FontImportOutput>::ok(std::move(output));
}

} // namespace vchar64
