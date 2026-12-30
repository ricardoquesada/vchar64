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

// Headless `QTEST_GUILESS_MAIN` suite verifying `vchar64::FontImporter` Stage 2
// (`fontPresetCharacters`, `convertRasterizedFontToState`) and `vchar64::mergeItemsToBudget`
// with zero `QGuiApplication`, `libfontconfig`, or `Qt6::Widgets` dependency.

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include "core/budgetmerger.h"
#include "core/documentimagerenderer.h"
#include "core/fontimporter.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"

namespace {

// Packs an 8-byte glyph into a 64-bit integer for bitwise distance testing.
[[nodiscard]] uint64_t PackGlyphBits(const State::CharGlyph& glyph) noexcept
{
    uint64_t bits = 0ULL;
    std::memcpy(&bits, glyph.data(), sizeof(uint64_t));
    return bits;
}

// Writes one 8x8 1bpp pattern into a `Format_Grayscale8` coverage bitmap using 0/255 values.
void StampOneBppCell(
    QImage& coverage,
    int cell_x,
    int cell_y,
    const State::CharGlyph& pattern)
{
    const int base_x = cell_x * 8;
    const int base_y = cell_y * 8;
    for (int local_y = 0; local_y < 8; ++local_y) {
        uint8_t* const row = coverage.scanLine(base_y + local_y) + base_x;
        const uint8_t row_byte = pattern[static_cast<size_t>(local_y)];
        for (int local_x = 0; local_x < 8; ++local_x) {
            const bool bit_set = ((static_cast<unsigned int>(row_byte) >> static_cast<unsigned int>(7 - local_x)) & 0x01U) != 0U;
            row[local_x] = bit_set ? 255U : 0U;
        }
    }
}

// Writes one 4x8 2bpp pattern into a `Format_Grayscale8` coverage bitmap using exact ramp values.
void StampTwoBppCell(
    QImage& coverage,
    int cell_x,
    int cell_y,
    const State::CharGlyph& pattern)
{
    static constexpr std::array<uint8_t, 4> kPenCoverages = { 0U, 80U, 150U, 240U };
    const int base_x = cell_x * 4;
    const int base_y = cell_y * 8;
    for (int local_y = 0; local_y < 8; ++local_y) {
        uint8_t* const row = coverage.scanLine(base_y + local_y) + base_x;
        const uint8_t row_byte = pattern[static_cast<size_t>(local_y)];
        for (int local_x = 0; local_x < 4; ++local_x) {
            const unsigned int shift = static_cast<unsigned int>(6 - (local_x * 2));
            const size_t pen_index = static_cast<size_t>((static_cast<unsigned int>(row_byte) >> shift) & 0x03U);
            row[local_x] = kPenCoverages[pen_index];
        }
    }
}

// Creates a zero-initialized synthetic `RasterizedGlyphBitmap`.
[[nodiscard]] vchar64::RasterizedGlyphBitmap MakeSyntheticRasterizedGlyph(
    char32_t code_point,
    int tile_width_chars,
    int tile_height_chars,
    int cell_pixel_width)
{
    vchar64::RasterizedGlyphBitmap glyph;
    glyph.codePoint = code_point;
    glyph.coverage = QImage(tile_width_chars * cell_pixel_width, tile_height_chars * 8, QImage::Format_Grayscale8);
    glyph.coverage.fill(0);
    glyph.clipped = false;
    return glyph;
}

// Encodes `index` (1..65535) into a non-blank 8-byte pattern where distinct indices differ
// across 4 duplicated rows (minimum pairwise Hamming distance >= 4 bits in 1bpp).
[[nodiscard]] State::CharGlyph MakeWellSpacedPattern(uint32_t index) noexcept
{
    const uint8_t low_byte = static_cast<uint8_t>(index & 0xFFU);
    const uint8_t high_byte = static_cast<uint8_t>(((index >> 8U) & 0x7FU) | 0x80U);
    return State::CharGlyph { low_byte, low_byte, low_byte, low_byte, high_byte, high_byte, high_byte, high_byte };
}

// Builds a synthetic `RasterizedFontSet` with `unique_non_blank_cells` distinct non-blank
// cells packed across `glyph_count` tiles of size `tile_width_chars x tile_height_chars`
// (trailing cells left blank). When `include_hamming1_pair` is true and
// `unique_non_blank_cells >= 2`, the final non-blank cell is a 1-bit mutation of the
// preceding cell so force-fit merging merges them deterministically.
[[nodiscard]] vchar64::RasterizedFontSet MakeUniqueCellFontSet(
    int tile_width_chars,
    int tile_height_chars,
    bool is_multicolor,
    int unique_non_blank_cells,
    bool include_hamming1_pair = false)
{
    const int cell_pixel_width = is_multicolor ? 4 : 8;
    const int tile_area = tile_width_chars * tile_height_chars;
    const int glyph_count = std::max(1, (unique_non_blank_cells + tile_area) / tile_area);

    vchar64::RasterizedFontSet font_set;
    font_set.tileWidthChars = tile_width_chars;
    font_set.tileHeightChars = tile_height_chars;
    font_set.cellPixelWidth = cell_pixel_width;
    font_set.autoTileWidthChars = tile_width_chars;
    font_set.glyphs.reserve(static_cast<size_t>(glyph_count));

    int placed = 0;
    for (int tile_index = 0; tile_index < glyph_count; ++tile_index) {
        const char32_t code_point = (tile_index == 0)
            ? U' '
            : static_cast<char32_t>(U'A' + static_cast<char32_t>(tile_index % 26));
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(
            code_point,
            tile_width_chars,
            tile_height_chars,
            cell_pixel_width);
        for (int cell_y = 0; cell_y < tile_height_chars; ++cell_y) {
            for (int cell_x = 0; cell_x < tile_width_chars; ++cell_x) {
                if (placed >= unique_non_blank_cells) {
                    continue;
                }
                State::CharGlyph pattern;
                if (include_hamming1_pair && placed == unique_non_blank_cells - 1 && unique_non_blank_cells >= 2) {
                    pattern = MakeWellSpacedPattern(static_cast<uint32_t>(placed));
                    pattern[0] = static_cast<uint8_t>(pattern[0] ^ 0x01U);
                } else {
                    pattern = MakeWellSpacedPattern(static_cast<uint32_t>(placed + 1));
                }
                if (is_multicolor) {
                    StampTwoBppCell(glyph.coverage, cell_x, cell_y, pattern);
                } else {
                    StampOneBppCell(glyph.coverage, cell_x, cell_y, pattern);
                }
                ++placed;
            }
        }
        font_set.glyphs.push_back(std::move(glyph));
    }
    return font_set;
}

// Reference 2bpp squared pen-index error for direct `mergeItemsToBudget` verification.
[[nodiscard]] double ReferenceTwoBppSquaredError(
    const State::CharGlyph& lhs,
    const State::CharGlyph& rhs) noexcept
{
    int sum = 0;
    for (size_t row = 0U; row < 8U; ++row) {
        for (unsigned int pair = 0U; pair < 4U; ++pair) {
            const unsigned int shift = 6U - (pair * 2U);
            const int lhs_pen = static_cast<int>((static_cast<unsigned int>(lhs[row]) >> shift) & 0x03U);
            const int rhs_pen = static_cast<int>((static_cast<unsigned int>(rhs[row]) >> shift) & 0x03U);
            const int delta = lhs_pen - rhs_pen;
            sum += delta * delta;
        }
    }
    return static_cast<double>(sum);
}

// Admissible 4-instruction 2bpp lower bound (count of differing 2-bit pixels).
[[nodiscard]] double ReferenceTwoBppLowerBound(uint64_t lhs, uint64_t rhs) noexcept
{
    const uint64_t diff = lhs ^ rhs;
    return static_cast<double>(std::popcount((diff | (diff >> 1U)) & 0x5555555555555555ULL));
}

// Fills an inclusive rectangle `[x0..x1] x [y0..y1]` in a `Format_Grayscale8` coverage image.
void FillCoverageRect(QImage& coverage, int x0, int y0, int x1, int y1, uint8_t value = 255U)
{
    for (int y = y0; y <= y1; ++y) {
        uint8_t* const row = coverage.scanLine(y);
        for (int x = x0; x <= x1; ++x) {
            row[x] = value;
        }
    }
}

} // namespace

class TestFontImporter : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testPresetsAndScreenCodeOrdering();
    void testOneBppHiResAndBitmapHiResQuantizationAndDedup();
    void testTwoBppMulticolorAndBitmapMulticolorRampAndThresholdEdge();
    void testOverBudgetClampingAndOptInForceFitMerger();
    void testBudgetMergerEdgeCasesAndLowerBoundEquivalence();
    void testHuge32x32TilesSpecimenScrollerMapsAndV6RoundTrip();
    void testErrorHandlingAndInputValidation();
    void testOpticalAndTrueTypeKerningAssembly();
    void testTrueTypePixelKerningSnapsToEvenGridInMulticolor();

private:
    int _savedPalette = Palette::PEPTO;
};

void TestFontImporter::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    _savedPalette = Palette::activePalette();
}

void TestFontImporter::cleanupTestCase()
{
    Palette::setActivePalette(_savedPalette);
}

void TestFontImporter::testPresetsAndScreenCodeOrdering()
{
    const QString uppercase = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kUppercaseAZ);
    QCOMPARE(uppercase.size(), 27);
    QCOMPARE(uppercase.at(0), QChar(u' '));
    QCOMPARE(uppercase.at(1), QChar(u'A'));
    QCOMPARE(uppercase.at(26), QChar(u'Z'));
    for (int i = 0; i < 26; ++i) {
        QCOMPARE(uppercase.at(1 + i), QChar(static_cast<char16_t>(u'A' + i)));
    }

    const QString alphanumeric = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kAlphanumeric);
    QCOMPARE(alphanumeric.size(), 47);
    QCOMPARE(alphanumeric.at(0), QChar(u' '));
    QCOMPARE(alphanumeric, QStringLiteral(" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?-:'\"()"));

    const QString c64_codes = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kC64ScreenCodes);
    QCOMPARE(c64_codes.size(), 64);
    QCOMPARE(c64_codes.at(0), QChar(u'@'));
    for (int i = 1; i <= 26; ++i) {
        QCOMPARE(c64_codes.at(i), QChar(static_cast<char16_t>(u'A' + (i - 1))));
    }
    QCOMPARE(c64_codes.at(27), QChar(u'['));
    QCOMPARE(c64_codes.at(28), QChar(u'\\'));
    QCOMPARE(c64_codes.at(29), QChar(u']'));
    QCOMPARE(c64_codes.at(30), QChar(u'^'));
    QCOMPARE(c64_codes.at(31), QChar(u'_'));
    QCOMPARE(c64_codes.at(32), QChar(u' '));
    QCOMPARE(c64_codes.at(33), QChar(u'!'));
    for (int i = 0; i < 10; ++i) {
        QCOMPARE(c64_codes.at(48 + i), QChar(static_cast<char16_t>(u'0' + i)));
    }
    QCOMPARE(c64_codes.at(63), QChar(u'?'));

    const QString printable = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kPrintableAscii);
    QCOMPARE(printable.size(), 95);
    QCOMPARE(printable.at(0), QChar(0x20));
    QCOMPARE(printable.at(94), QChar(0x7E));
    for (int i = 0; i < 95; ++i) {
        QCOMPARE(printable.at(i), QChar(static_cast<char16_t>(0x20 + i)));
    }

    const QString custom = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kCustom);
    QVERIFY(custom.isEmpty());
}

void TestFontImporter::testOneBppHiResAndBitmapHiResQuantizationAndDedup()
{
    // 1. Threshold cutpoints & MSB-first bit packing on a 1x1 cell.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 1;
        font_set.tileHeightChars = 1;
        font_set.cellPixelWidth = 8;
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(U'A', 1, 1, 8);
        static constexpr std::array<uint8_t, 8> kRow0 = { 0U, 127U, 128U, 255U, 128U, 127U, 1U, 254U };
        uint8_t* const line = glyph.coverage.scanLine(0);
        std::copy_n(kRow0.data(), 8U, line);
        font_set.glyphs.push_back(std::move(glyph));

        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.threshold = 128;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const int char_index = result.value().state->getTileCharIndex(0, 0, 0);
        QCOMPARE(char_index, 1);
        QCOMPARE(result.value().state->getCharAtIndex(char_index)[0], uint8_t { 0x39U });

        // threshold == 1: v == 0 -> bit 0, v == 1 -> bit 1.
        options.threshold = 1;
        const vchar64::Result<vchar64::FontImportOutput> threshold1_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(threshold1_result.isOk());
        QCOMPARE(threshold1_result.value().state->getCharAtIndex(1)[0], uint8_t { 0x7FU });

        // Out-of-range threshold == 0 clamps to 1 (v == 0 stays 0).
        options.threshold = 0;
        const vchar64::Result<vchar64::FontImportOutput> threshold0_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(threshold0_result.isOk());
        QCOMPARE(threshold0_result.value().state->getCharAtIndex(1)[0], uint8_t { 0x7FU });

        // threshold == 255: v == 254 -> 0, v == 255 -> 1 (only bit 4 set -> 0x10U).
        options.threshold = 255;
        const vchar64::Result<vchar64::FontImportOutput> threshold255_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(threshold255_result.isOk());
        QCOMPARE(threshold255_result.value().state->getCharAtIndex(1)[0], uint8_t { 0x10U });

        // Out-of-range threshold == 300 clamps to 255.
        options.threshold = 300;
        const vchar64::Result<vchar64::FontImportOutput> threshold300_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(threshold300_result.isOk());
        QCOMPARE(threshold300_result.value().state->getCharAtIndex(1)[0], uint8_t { 0x10U });
    }

    // 2. Blank slot 0 pinning, exact dedup & 1:1 non-deduplicated tiles + VIC-II pens.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 2;
        font_set.tileHeightChars = 2;
        font_set.cellPixelWidth = 8;

        static constexpr State::CharGlyph kSolidGlyph { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
        static constexpr State::CharGlyph kStripedGlyph { 0xAAU, 0x55U, 0xAAU, 0x55U, 0xAAU, 0x55U, 0xAAU, 0x55U };

        // Glyph 0: all solid (no blank cells!).
        vchar64::RasterizedGlyphBitmap glyph_o = MakeSyntheticRasterizedGlyph(U'O', 2, 2, 8);
        for (int cell_y = 0; cell_y < 2; ++cell_y) {
            for (int cell_x = 0; cell_x < 2; ++cell_x) {
                StampOneBppCell(glyph_o.coverage, cell_x, cell_y, kSolidGlyph);
            }
        }
        // Glyph 1: identical to glyph 0 (must NOT be deduplicated as a tile).
        vchar64::RasterizedGlyphBitmap glyph_zero = glyph_o;
        glyph_zero.codePoint = U'0';

        // Glyph 2: top row blank, bottom row striped.
        vchar64::RasterizedGlyphBitmap glyph_equals = MakeSyntheticRasterizedGlyph(U'=', 2, 2, 8);
        StampOneBppCell(glyph_equals.coverage, 0, 1, kStripedGlyph);
        StampOneBppCell(glyph_equals.coverage, 1, 1, kStripedGlyph);

        // Glyph 3: all blank Space.
        vchar64::RasterizedGlyphBitmap glyph_space = MakeSyntheticRasterizedGlyph(U' ', 2, 2, 8);

        font_set.glyphs.push_back(std::move(glyph_o));
        font_set.glyphs.push_back(std::move(glyph_zero));
        font_set.glyphs.push_back(std::move(glyph_equals));
        font_set.glyphs.push_back(std::move(glyph_space));

        // Text Hi-Res verification.
        vchar64::FontImportOptions hires_options;
        hires_options.characterMode = State::CHARACTER_MODE_HIRES;
        hires_options.backgroundColor = 6U;
        hires_options.foregroundColor = 1U;
        const vchar64::Result<vchar64::FontImportOutput> hires_result = vchar64::convertRasterizedFontToState(font_set, hires_options);
        QVERIFY2(hires_result.isOk(), qPrintable(hires_result.errorMessage()));

        const State& hires_state = *hires_result.value().state;
        const vchar64::FontImportStats& hires_stats = hires_result.value().stats;
        QCOMPARE(hires_state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(hires_state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(hires_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(hires_state.getGlobalColorForPen(State::PEN_FOREGROUND), 1);
        QCOMPARE(hires_state.charset().size(), static_cast<size_t>(2048U));
        QVERIFY(!hires_state.hasAnyScreenColorMap());
        QVERIFY(hires_state.getLoadedFilename().isEmpty());
        QVERIFY(hires_state.getSavedFilename().isEmpty());

        // Blank slot 0 is pinned even though glyph 0 had no blank cells.
        for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            QCOMPARE(hires_state.charset()[byte_index], uint8_t { 0x00U });
        }
        // Only 3 unique glyphs total: blank (0), solid (1), striped (2).
        QCOMPARE(hires_stats.uniqueCharsBeforeMerge, 3);
        QCOMPARE(hires_stats.finalCharCount, 3);
        QCOMPARE(hires_state.maxTiles(), 4);

        // Tiles 0 and 1 remain distinct tile indices referencing the same deduplicated solid char (1).
        for (int cell_y = 0; cell_y < 2; ++cell_y) {
            for (int cell_x = 0; cell_x < 2; ++cell_x) {
                QCOMPARE(hires_state.getTileCharIndex(0, cell_x, cell_y), 1);
                QCOMPARE(hires_state.getTileCharIndex(1, cell_x, cell_y), 1);
                QCOMPARE(hires_state.getTileCharIndex(3, cell_x, cell_y), 0);
            }
        }
        QCOMPARE(hires_state.getTileCharIndex(2, 0, 0), 0);
        QCOMPARE(hires_state.getTileCharIndex(2, 1, 0), 0);
        QCOMPARE(hires_state.getTileCharIndex(2, 0, 1), 2);
        QCOMPARE(hires_state.getTileCharIndex(2, 1, 1), 2);

        // Bitmap Hi-Res verification.
        vchar64::FontImportOptions bitmap_options;
        bitmap_options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        bitmap_options.backgroundColor = 6U;
        bitmap_options.foregroundColor = 14U;
        const vchar64::Result<vchar64::FontImportOutput> bitmap_result = vchar64::convertRasterizedFontToState(font_set, bitmap_options);
        QVERIFY2(bitmap_result.isOk(), qPrintable(bitmap_result.errorMessage()));

        const State& bitmap_state = *bitmap_result.value().state;
        const vchar64::FontImportStats& bitmap_stats = bitmap_result.value().stats;
        QCOMPARE(bitmap_state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(bitmap_state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(bitmap_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(bitmap_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(bitmap_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
        QCOMPARE(bitmap_state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(bitmap_state.charset().size(), static_cast<size_t>(std::max(1, bitmap_stats.finalCharCount)) * 8U);
        QVERIFY(!bitmap_state.tileScreenColors().empty());
        for (int tile_index = 0; tile_index < bitmap_state.maxTiles(); ++tile_index) {
            QCOMPARE(bitmap_state.tileScreenColors()[static_cast<size_t>(tile_index)], uint8_t { 0xE6U });
            QCOMPARE(bitmap_state.getScreenColorForTile(tile_index), uint8_t { 0xE6U });
        }
        QCOMPARE(bitmap_state.screenColorMaps().size(), static_cast<size_t>(1U));
        for (const uint8_t entry : bitmap_state.screenColorMaps()[0]) {
            QCOMPARE(entry, uint8_t { 0xE6U });
        }
        QVERIFY(bitmap_state.getLoadedFilename().isEmpty());
        QVERIFY(bitmap_state.getSavedFilename().isEmpty());
    }
}

void TestFontImporter::testTwoBppMulticolorAndBitmapMulticolorRampAndThresholdEdge()
{
    // 1. Exact 4-shade ramp cutpoints at threshold == 128 ({c1=64, c2=128, c3=191}).
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 1;
        font_set.tileHeightChars = 1;
        font_set.cellPixelWidth = 4;

        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(U'M', 1, 1, 4);
        static constexpr std::array<uint8_t, 4> kRow0 = { 0U, 63U, 64U, 127U };
        static constexpr std::array<uint8_t, 4> kRow1 = { 128U, 190U, 191U, 255U };
        static constexpr std::array<uint8_t, 4> kRow2 = { 0U, 64U, 128U, 191U };
        std::copy_n(kRow0.data(), 4U, glyph.coverage.scanLine(0));
        std::copy_n(kRow1.data(), 4U, glyph.coverage.scanLine(1));
        std::copy_n(kRow2.data(), 4U, glyph.coverage.scanLine(2));
        font_set.glyphs.push_back(std::move(glyph));

        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.threshold = 128;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const uint8_t* const char_bytes = result.value().state->getCharAtIndex(1);
        QCOMPARE(char_bytes[0], uint8_t { 0x05U });
        QCOMPARE(char_bytes[1], uint8_t { 0xAFU });
        QCOMPARE(char_bytes[2], uint8_t { 0x1BU });
    }

    // 2. CRITICAL threshold == 1 (and clamped 0) zero-coverage guard + threshold == 255.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 1;
        font_set.tileHeightChars = 1;
        font_set.cellPixelWidth = 4;

        vchar64::RasterizedGlyphBitmap blank_glyph = MakeSyntheticRasterizedGlyph(U' ', 1, 1, 4);
        vchar64::RasterizedGlyphBitmap edge_glyph = MakeSyntheticRasterizedGlyph(U'E', 1, 1, 4);
        static constexpr std::array<uint8_t, 4> kRowThreshold1 = { 0U, 1U, 127U, 255U };
        static constexpr std::array<uint8_t, 4> kRowThreshold255 = { 0U, 126U, 127U, 255U };
        std::copy_n(kRowThreshold1.data(), 4U, edge_glyph.coverage.scanLine(0));
        std::copy_n(kRowThreshold255.data(), 4U, edge_glyph.coverage.scanLine(1));

        font_set.glyphs.push_back(std::move(blank_glyph));
        font_set.glyphs.push_back(std::move(edge_glyph));

        // threshold == 1: all-zero row MUST stay pen 00 (0x00U), never pen 01!
        for (const int test_threshold : { 1, 0 }) {
            vchar64::FontImportOptions options;
            options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            options.threshold = test_threshold;
            const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
            QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
            QCOMPARE(result.value().state->getTileCharIndex(0, 0, 0), 0);
            const uint8_t* const blank_bytes = result.value().state->getCharAtIndex(0);
            for (int row = 0; row < 8; ++row) {
                QCOMPARE(blank_bytes[row], uint8_t { 0x00U });
            }
            const int edge_index = result.value().state->getTileCharIndex(1, 0, 0);
            QCOMPARE(edge_index, 1);
            // {0, 1, 127, 255} with c1=1, c2=1, c3=128 -> 00_10_10_11 = 0x2BU.
            QCOMPARE(result.value().state->getCharAtIndex(edge_index)[0], uint8_t { 0x2BU });
            // Rows 2..7 are all zero -> 0x00U.
            QCOMPARE(result.value().state->getCharAtIndex(edge_index)[2], uint8_t { 0x00U });
        }

        // threshold == 255: c1=127, c2=255, c3=255 -> {0, 126, 127, 255} == 00_00_01_11 = 0x07U.
        vchar64::FontImportOptions threshold255_options;
        threshold255_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        threshold255_options.threshold = 255;
        const vchar64::Result<vchar64::FontImportOutput> threshold255_result = vchar64::convertRasterizedFontToState(font_set, threshold255_options);
        QVERIFY2(threshold255_result.isOk(), qPrintable(threshold255_result.errorMessage()));
        const int edge_index = threshold255_result.value().state->getTileCharIndex(1, 0, 0);
        QCOMPARE(threshold255_result.value().state->getCharAtIndex(edge_index)[1], uint8_t { 0x07U });
    }

    // 3. Text Multicolor vs Bitmap Multicolor VIC-II pens & bit-3 Color RAM behavior.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 1;
        font_set.tileHeightChars = 1;
        font_set.cellPixelWidth = 4;
        font_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'A', 1, 1, 4));

        // Text Multicolor with fg = 1 -> (1 & 7) | 8 = 9; fg = 15 -> (15 & 7) | 8 = 15.
        static constexpr std::array<std::pair<uint8_t, int>, 2> kForegroundCases = { {
            { 1U, 9 },
            { 15U, 15 },
        } };
        for (const auto& [input_foreground, expected_foreground] : kForegroundCases) {
            vchar64::FontImportOptions multicolor_options;
            multicolor_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            multicolor_options.backgroundColor = 0U;
            multicolor_options.multicolor1Color = 11U;
            multicolor_options.multicolor2Color = 12U;
            multicolor_options.foregroundColor = input_foreground;
            const vchar64::Result<vchar64::FontImportOutput> multicolor_result = vchar64::convertRasterizedFontToState(font_set, multicolor_options);
            QVERIFY2(multicolor_result.isOk(), qPrintable(multicolor_result.errorMessage()));
            const State& multicolor_state = *multicolor_result.value().state;
            QCOMPARE(multicolor_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
            QCOMPARE(multicolor_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
            QCOMPARE(multicolor_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 12);
            QCOMPARE(multicolor_state.getGlobalColorForPen(State::PEN_FOREGROUND), expected_foreground);
            QVERIFY(multicolor_state.shouldBeDisplayedInMulticolor2(0));
            QVERIFY(!multicolor_state.hasAnyScreenColorMap());
        }

        // Bitmap Multicolor with fg = 2 -> preserves full 4-bit color (2) without | 0x08U.
        vchar64::FontImportOptions bitmap_multicolor_options;
        bitmap_multicolor_options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        bitmap_multicolor_options.backgroundColor = 0U;
        bitmap_multicolor_options.multicolor1Color = 11U;
        bitmap_multicolor_options.multicolor2Color = 12U;
        bitmap_multicolor_options.foregroundColor = 2U;
        const vchar64::Result<vchar64::FontImportOutput> bitmap_multicolor_result = vchar64::convertRasterizedFontToState(font_set, bitmap_multicolor_options);
        QVERIFY2(bitmap_multicolor_result.isOk(), qPrintable(bitmap_multicolor_result.errorMessage()));
        const State& bitmap_multicolor_state = *bitmap_multicolor_result.value().state;
        QCOMPARE(bitmap_multicolor_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(bitmap_multicolor_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
        QCOMPARE(bitmap_multicolor_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 12);
        QCOMPARE(bitmap_multicolor_state.getGlobalColorForPen(State::PEN_FOREGROUND), 2);
        QVERIFY(!bitmap_multicolor_state.tileScreenColors().empty());
        for (int tile_index = 0; tile_index < bitmap_multicolor_state.maxTiles(); ++tile_index) {
            QCOMPARE(bitmap_multicolor_state.tileScreenColors()[static_cast<size_t>(tile_index)], uint8_t { 0xBCU });
            QCOMPARE(bitmap_multicolor_state.getScreenColorForTile(tile_index), uint8_t { 0xBCU });
        }
        QCOMPARE(bitmap_multicolor_state.screenColorMaps().size(), static_cast<size_t>(1U));
        for (const uint8_t entry : bitmap_multicolor_state.screenColorMaps()[0]) {
            QCOMPARE(entry, uint8_t { 0xBCU });
        }
    }
}

void TestFontImporter::testOverBudgetClampingAndOptInForceFitMerger()
{
    // 1. Text Hi-Res > 256 unique cells (320 non-blank + blank = 321) with a Hamming-1 pair.
    {
        const vchar64::RasterizedFontSet font_set = MakeUniqueCellFontSet(4, 4, false, 320, true);

        // Clamp mode (forceFitCharLimit = false).
        vchar64::FontImportOptions clamp_options;
        clamp_options.characterMode = State::CHARACTER_MODE_HIRES;
        clamp_options.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_result = vchar64::convertRasterizedFontToState(font_set, clamp_options);
        QVERIFY2(clamp_result.isOk(), qPrintable(clamp_result.errorMessage()));

        const State& clamp_state = *clamp_result.value().state;
        const vchar64::FontImportStats& clamp_stats = clamp_result.value().stats;
        QCOMPARE(clamp_stats.exceededCharLimit, true);
        QCOMPARE(clamp_stats.uniqueCharsBeforeMerge, 321);
        QCOMPARE(clamp_stats.finalCharCount, 256);
        QCOMPARE(clamp_stats.charLimit, 256);
        QCOMPARE(clamp_stats.mergedCharsCount, 0);
        QCOMPARE(clamp_state.charset().size(), static_cast<size_t>(2048U));
        for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            QCOMPARE(clamp_state.charset()[byte_index], uint8_t { 0x00U });
        }
        bool saw_clamped_entry = false;
        for (const uint16_t entry : clamp_state.tileTable()) {
            QVERIFY(entry <= 255U);
            if (entry == 255U) {
                saw_clamped_entry = true;
            }
        }
        QVERIFY(saw_clamped_entry);
        QCOMPARE(clamp_state.tileTable()[319], uint16_t { 255U });
        QVERIFY(!DocumentImageRenderer::renderTileset(clamp_state).isNull());

        // Opt-in force-fit mode (forceFitCharLimit = true).
        vchar64::FontImportOptions force_fit_options = clamp_options;
        force_fit_options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> force_fit_result = vchar64::convertRasterizedFontToState(font_set, force_fit_options);
        QVERIFY2(force_fit_result.isOk(), qPrintable(force_fit_result.errorMessage()));

        const State& force_fit_state = *force_fit_result.value().state;
        const vchar64::FontImportStats& force_fit_stats = force_fit_result.value().stats;
        QCOMPARE(force_fit_stats.exceededCharLimit, false);
        QCOMPARE(force_fit_stats.finalCharCount, 256);
        QCOMPARE(force_fit_stats.mergedCharsCount, 65);
        for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            QCOMPARE(force_fit_state.charset()[byte_index], uint8_t { 0x00U });
        }
        for (const uint16_t entry : force_fit_state.tileTable()) {
            QVERIFY(entry < 256U);
        }
        // Blank trailing cell still maps to pinned blank slot 0.
        QCOMPARE(force_fit_state.tileTable()[320], uint16_t { 0U });
        // Hamming-1 pair at indices 318 and 319 must collapse to the exact same char index.
        QCOMPARE(force_fit_state.tileTable()[318], force_fit_state.tileTable()[319]);
    }

    // 2. Text Multicolor > 256 (300 unique non-blank 2bpp cells).
    {
        const vchar64::RasterizedFontSet font_set = MakeUniqueCellFontSet(4, 4, true, 300);

        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(clamp_result.isOk(), qPrintable(clamp_result.errorMessage()));
        QCOMPARE(clamp_result.value().stats.exceededCharLimit, true);
        QCOMPARE(clamp_result.value().stats.finalCharCount, 256);
        for (const uint16_t entry : clamp_result.value().state->tileTable()) {
            QVERIFY(entry <= 255U);
        }

        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> force_fit_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(force_fit_result.isOk(), qPrintable(force_fit_result.errorMessage()));
        QCOMPARE(force_fit_result.value().stats.exceededCharLimit, false);
        QCOMPARE(force_fit_result.value().stats.finalCharCount, 256);
        QCOMPARE(force_fit_result.value().stats.mergedCharsCount, 45);
        for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            QCOMPARE(force_fit_result.value().state->charset()[byte_index], uint8_t { 0x00U });
        }
        QCOMPARE(force_fit_result.value().state->tileTable()[300], uint16_t { 0U });
    }

    // 3. Bitmap Hi-Res (4,200 unique 1bpp cells) & Bitmap Multicolor (4,200 unique 2bpp cells).
    for (const State::CharacterMode mode : { State::CHARACTER_MODE_BITMAP_HIRES, State::CHARACTER_MODE_BITMAP_MULTICOLOR }) {
        const bool is_multicolor = (mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        const vchar64::RasterizedFontSet font_set = MakeUniqueCellFontSet(16, 16, is_multicolor, 4200);

        vchar64::FontImportOptions options;
        options.characterMode = mode;
        options.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(clamp_result.isOk(), qPrintable(clamp_result.errorMessage()));
        QCOMPARE(clamp_result.value().stats.charLimit, 4096);
        QCOMPARE(clamp_result.value().stats.finalCharCount, 4096);
        QCOMPARE(clamp_result.value().stats.exceededCharLimit, true);
        for (const uint16_t entry : clamp_result.value().state->tileTable()) {
            QVERIFY(entry <= 4095U);
        }

        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> force_fit_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(force_fit_result.isOk(), qPrintable(force_fit_result.errorMessage()));
        QCOMPARE(force_fit_result.value().stats.exceededCharLimit, false);
        QCOMPARE(force_fit_result.value().stats.finalCharCount, 4096);
        QCOMPARE(force_fit_result.value().stats.mergedCharsCount, 105);
        for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
            QCOMPARE(force_fit_result.value().state->charset()[byte_index], uint8_t { 0x00U });
        }
        QCOMPARE(force_fit_result.value().state->tileTable()[4200], uint16_t { 0U });
    }

    // 4. Exact boundary: 256 unique including blank (255 non-blank + blank) in Text Hi-Res.
    {
        const vchar64::RasterizedFontSet font_set = MakeUniqueCellFontSet(4, 4, false, 255);
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        QCOMPARE(result.value().stats.uniqueCharsBeforeMerge, 256);
        QCOMPARE(result.value().stats.finalCharCount, 256);
        QCOMPARE(result.value().stats.exceededCharLimit, false);
        QCOMPARE(result.value().stats.mergedCharsCount, 0);
    }
}

void TestFontImporter::testBudgetMergerEdgeCasesAndLowerBoundEquivalence()
{
    // 1. Empty weights returns {} and clears outSurvivors.
    {
        std::vector<int> empty_weights;
        std::vector<int> survivors { 7, 8, 9 };
        const std::vector<int> remap = vchar64::mergeItemsToBudget(
            empty_weights,
            16,
            8,
            [](int, int) -> double { return 1.0; },
            survivors);
        QVERIFY(remap.empty());
        QVERIFY(survivors.empty());
    }

    // 2. targetCount <= 0 clamps to 1.
    for (const int bad_target : { 0, -5 }) {
        std::vector<int> weights { 10, 3, 2, 1 };
        std::vector<int> survivors;
        const std::vector<int> remap = vchar64::mergeItemsToBudget(
            weights,
            16,
            bad_target,
            [](int a, int b) -> double { return static_cast<double>(std::abs(a - b)); },
            survivors);
        QCOMPARE(survivors.size(), static_cast<size_t>(1U));
        QCOMPARE(survivors[0], 0);
        QCOMPARE(remap, (std::vector<int> { 0, 0, 0, 0 }));
    }

    // 3. N <= targetCount returns identity map.
    {
        std::vector<int> weights { 5, 2, 8, 1 };
        std::vector<int> survivors;
        const std::vector<int> remap = vchar64::mergeItemsToBudget(
            weights,
            16,
            4,
            [](int, int) -> double { return 1.0; },
            survivors);
        QCOMPARE(survivors, (std::vector<int> { 0, 1, 2, 3 }));
        QCOMPARE(remap, (std::vector<int> { 0, 1, 2, 3 }));
    }

    // 4. Bit-exact equivalence between ZeroLowerBound and popcount LowerBoundFn on 120 1bpp
    //    and 120 2bpp glyphs merged to targetCount = 32 with preClusterThreshold = 64
    //    (exercising BOTH Loop 1 pre-clustering and Loop 2 iterative merging + neighbor updates).
    constexpr int kItemCount = 120;
    constexpr int kPreClusterThreshold = 64;
    constexpr int kTargetCount = 32;

    std::vector<State::CharGlyph> glyphs(static_cast<size_t>(kItemCount));
    std::vector<uint64_t> bits(static_cast<size_t>(kItemCount), 0ULL);
    std::vector<int> base_weights(static_cast<size_t>(kItemCount), 1);

    uint64_t lcg_state = 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < kItemCount; ++i) {
        if (i == 0) {
            glyphs[0] = State::CharGlyph { };
            base_weights[0] = 50000;
        } else {
            for (size_t row = 0U; row < 8U; ++row) {
                lcg_state = (lcg_state * 6364136223846793005ULL) + 1442695040888963407ULL;
                glyphs[static_cast<size_t>(i)][row] = static_cast<uint8_t>((lcg_state >> 40U) & 0xFFU);
            }
            // Inject deliberate near-duplicates and varied weights to stress partner invalidation.
            if (i % 7 == 0) {
                glyphs[static_cast<size_t>(i)] = glyphs[static_cast<size_t>(i - 1)];
                glyphs[static_cast<size_t>(i)][static_cast<size_t>(i % 8)] ^= 0x03U;
            }
            base_weights[static_cast<size_t>(i)] = 1 + ((i * 5) % 13);
        }
        bits[static_cast<size_t>(i)] = PackGlyphBits(glyphs[static_cast<size_t>(i)]);
    }

    // 1bpp dataset equivalence.
    {
        std::vector<int> reference_weights = base_weights;
        std::vector<int> pruned_weights = base_weights;
        std::vector<int> reference_survivors;
        std::vector<int> pruned_survivors;

        const auto hamming_distance = [&](int lhs_index, int rhs_index) -> double {
            return static_cast<double>(
                std::popcount(bits[static_cast<size_t>(lhs_index)] ^ bits[static_cast<size_t>(rhs_index)]));
        };

        const std::vector<int> reference_remap = vchar64::mergeItemsToBudget(
            reference_weights,
            kPreClusterThreshold,
            kTargetCount,
            hamming_distance,
            reference_survivors);
        const std::vector<int> pruned_remap = vchar64::mergeItemsToBudget(
            pruned_weights,
            kPreClusterThreshold,
            kTargetCount,
            hamming_distance,
            pruned_survivors,
            hamming_distance);

        QCOMPARE(pruned_survivors.size(), static_cast<size_t>(kTargetCount));
        QCOMPARE(pruned_survivors, reference_survivors);
        QCOMPARE(pruned_remap, reference_remap);
        QCOMPARE(pruned_weights, reference_weights);
    }

    // 2bpp dataset equivalence.
    {
        std::vector<int> reference_weights = base_weights;
        std::vector<int> pruned_weights = base_weights;
        std::vector<int> reference_survivors;
        std::vector<int> pruned_survivors;

        const auto squared_error = [&](int lhs_index, int rhs_index) -> double {
            return ReferenceTwoBppSquaredError(
                glyphs[static_cast<size_t>(lhs_index)],
                glyphs[static_cast<size_t>(rhs_index)]);
        };
        const auto lower_bound = [&](int lhs_index, int rhs_index) -> double {
            return ReferenceTwoBppLowerBound(
                bits[static_cast<size_t>(lhs_index)],
                bits[static_cast<size_t>(rhs_index)]);
        };

        const std::vector<int> reference_remap = vchar64::mergeItemsToBudget(
            reference_weights,
            kPreClusterThreshold,
            kTargetCount,
            squared_error,
            reference_survivors);
        const std::vector<int> pruned_remap = vchar64::mergeItemsToBudget(
            pruned_weights,
            kPreClusterThreshold,
            kTargetCount,
            squared_error,
            pruned_survivors,
            lower_bound);

        QCOMPARE(pruned_survivors.size(), static_cast<size_t>(kTargetCount));
        QCOMPARE(pruned_survivors, reference_survivors);
        QCOMPARE(pruned_remap, reference_remap);
        QCOMPARE(pruned_weights, reference_weights);
    }
}

void TestFontImporter::testHuge32x32TilesSpecimenScrollerMapsAndV6RoundTrip()
{
    // 1. 10 synthetic 32x32 Bitmap Hi-Res glyphs with Space at index 3.
    vchar64::RasterizedFontSet font_set;
    font_set.tileWidthChars = 32;
    font_set.tileHeightChars = 32;
    font_set.cellPixelWidth = 8;
    font_set.autoTileWidthChars = 32;

    for (int i = 0; i < 10; ++i) {
        const char32_t code_point = (i == 3) ? U' ' : static_cast<char32_t>(U'A' + static_cast<char32_t>(i));
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(code_point, 32, 32, 8);
        if (i != 3) {
            // Stamp distinct corner cells at (0,0), (31,0), (0,31), (31,31).
            StampOneBppCell(glyph.coverage, 0, 0, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 1)));
            StampOneBppCell(glyph.coverage, 31, 0, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 2)));
            StampOneBppCell(glyph.coverage, 0, 31, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 3)));
            StampOneBppCell(glyph.coverage, 31, 31, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 4)));
        }
        font_set.glyphs.push_back(std::move(glyph));
    }

    // kSpecimenGrid with Space at index 3: cols = min(10, max(4, 40/32)) = 4, rows = 3.
    vchar64::FontImportOptions bitmap_options;
    bitmap_options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
    bitmap_options.mapLayout = vchar64::FontMapLayout::kSpecimenGrid;
    bitmap_options.backgroundColor = 0U;
    bitmap_options.foregroundColor = 1U;
    const vchar64::Result<vchar64::FontImportOutput> specimen_result = vchar64::convertRasterizedFontToState(font_set, bitmap_options);
    QVERIFY2(specimen_result.isOk(), qPrintable(specimen_result.errorMessage()));

    const State& specimen_state = *specimen_result.value().state;
    QCOMPARE(specimen_state.tileProperties().size, QSize(32, 32));
    QCOMPARE(specimen_state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(specimen_state.tileProperties().tileCount, 10);
    QCOMPARE(specimen_state.tileTable().size(), static_cast<size_t>(10U * 1024U));
    QCOMPARE(specimen_state.mapSize(), QSize(4, 3));
    for (int i = 0; i < 10; ++i) {
        QCOMPARE(specimen_state.map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
    }
    QCOMPARE(specimen_state.map()[10], uint16_t { 3U });
    QCOMPARE(specimen_state.map()[11], uint16_t { 3U });

    // Bitmap ExportProperties default: CHARSET | TILES | MAP | SCREEN_COLORS | KERNING (0x01C3).
    const uint16_t expected_bitmap_features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET
        | State::EXPORT_FEATURE_TILES
        | State::EXPORT_FEATURE_MAP
        | State::EXPORT_FEATURE_SCREEN_COLORS
        | State::EXPORT_FEATURE_KERNING);
    QCOMPARE(expected_bitmap_features, uint16_t { 0x01C3U });
    QCOMPARE(specimen_state.exportProperties().features, expected_bitmap_features);

    // Repeat with NO Space codePoint in glyphs: trailing cells fall back to 0.
    vchar64::RasterizedFontSet no_space_set = font_set;
    no_space_set.glyphs[3].codePoint = U'X';
    const vchar64::Result<vchar64::FontImportOutput> no_space_result = vchar64::convertRasterizedFontToState(no_space_set, bitmap_options);
    QVERIFY(no_space_result.isOk());
    QCOMPARE(no_space_result.value().state->map()[10], uint16_t { 0U });
    QCOMPARE(no_space_result.value().state->map()[11], uint16_t { 0U });

    // Repeat with 3 glyphs (N < 4): cols == 3, rows == 1, zero trailing cells.
    vchar64::RasterizedFontSet small_set = font_set;
    small_set.glyphs.resize(3);
    const vchar64::Result<vchar64::FontImportOutput> small_result = vchar64::convertRasterizedFontToState(small_set, bitmap_options);
    QVERIFY(small_result.isOk());
    QCOMPARE(small_result.value().state->mapSize(), QSize(3, 1));
    QCOMPARE(small_result.value().state->map(), (State::MapBuffer { 0U, 1U, 2U }));

    // Repeat with 47 glyphs at 4x4: cols == 10, rows == 5, cells 47..49 == Space tile index (5).
    {
        vchar64::RasterizedFontSet alphanumeric_set;
        alphanumeric_set.tileWidthChars = 4;
        alphanumeric_set.tileHeightChars = 4;
        alphanumeric_set.cellPixelWidth = 8;
        for (int i = 0; i < 47; ++i) {
            const char32_t code_point = (i == 5) ? U' ' : static_cast<char32_t>(U'!' + static_cast<char32_t>(i));
            alphanumeric_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(code_point, 4, 4, 8));
        }
        vchar64::FontImportOptions text_options;
        text_options.characterMode = State::CHARACTER_MODE_HIRES;
        text_options.mapLayout = vchar64::FontMapLayout::kSpecimenGrid;
        const vchar64::Result<vchar64::FontImportOutput> alphanumeric_result = vchar64::convertRasterizedFontToState(alphanumeric_set, text_options);
        QVERIFY(alphanumeric_result.isOk());
        QCOMPARE(alphanumeric_result.value().state->mapSize(), QSize(10, 5));
        for (int i = 0; i < 47; ++i) {
            QCOMPARE(alphanumeric_result.value().state->map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
        }
        QCOMPARE(alphanumeric_result.value().state->map()[47], uint16_t { 5U });
        QCOMPARE(alphanumeric_result.value().state->map()[48], uint16_t { 5U });
        QCOMPARE(alphanumeric_result.value().state->map()[49], uint16_t { 5U });

        // Text ExportProperties default: CHARSET | TILES | MAP | KERNING (0x0143).
        const uint16_t expected_text_features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_KERNING);
        QCOMPARE(expected_text_features, uint16_t { 0x0143U });
        QCOMPARE(alphanumeric_result.value().state->exportProperties().features, expected_text_features);
    }

    // kSingleScrollerRow: mapSize == QSize(10, 1), cells 0..9 == 0..9.
    {
        vchar64::FontImportOptions scroller_options = bitmap_options;
        scroller_options.mapLayout = vchar64::FontMapLayout::kSingleScrollerRow;
        const vchar64::Result<vchar64::FontImportOutput> scroller_result = vchar64::convertRasterizedFontToState(font_set, scroller_options);
        QVERIFY(scroller_result.isOk());
        QCOMPARE(scroller_result.value().state->mapSize(), QSize(10, 1));
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(scroller_result.value().state->map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
        }
    }

    // .vchar64proj v6 save/reload round-trip for the 32x32 Bitmap Hi-Res specimen State.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString project_path = QDir(temp_dir.path()).filePath(QStringLiteral("huge_font_32x32.vchar64proj"));

        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(specimen_state, project_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));

        QCOMPARE(reloaded.characterMode(), specimen_state.characterMode());
        QCOMPARE(reloaded.tileProperties(), specimen_state.tileProperties());
        QCOMPARE(reloaded.charset(), specimen_state.charset());
        QCOMPARE(reloaded.tileTable(), specimen_state.tileTable());
        QCOMPARE(reloaded.tileColors(), specimen_state.tileColors());
        QCOMPARE(reloaded.tileScreenColors(), specimen_state.tileScreenColors());
        QCOMPARE(reloaded.mapSize(), specimen_state.mapSize());
        QCOMPARE(reloaded.map(), specimen_state.map());
        QCOMPARE(reloaded.screenColorMaps(), specimen_state.screenColorMaps());
        QCOMPARE(reloaded.exportProperties(), specimen_state.exportProperties());
        QCOMPARE(reloaded.fontKerning(), specimen_state.fontKerning());
    }
}

void TestFontImporter::testErrorHandlingAndInputValidation()
{
    const auto make_valid_set = [](bool is_multicolor = false) {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 2;
        font_set.tileHeightChars = 2;
        font_set.cellPixelWidth = is_multicolor ? 4 : 8;
        font_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'A', 2, 2, font_set.cellPixelWidth));
        return font_set;
    };

    // 1. Extended Color Mode rejected with UnsupportedFormat.
    {
        const vchar64::RasterizedFontSet font_set = make_valid_set();
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::UnsupportedFormat);
    }

    // 2. Empty glyphs rejected with InvalidDimensions.
    {
        vchar64::RasterizedFontSet font_set = make_valid_set();
        font_set.glyphs.clear();
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, { });
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 3. Invalid tileWidthChars / tileHeightChars in {0, -1, 33}.
    for (const int bad_dimension : { 0, -1, 33 }) {
        vchar64::RasterizedFontSet bad_width_set = make_valid_set();
        bad_width_set.tileWidthChars = bad_dimension;
        const vchar64::Result<vchar64::FontImportOutput> width_result = vchar64::convertRasterizedFontToState(bad_width_set, { });
        QVERIFY(!width_result.isOk());
        QCOMPARE(width_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_height_set = make_valid_set();
        bad_height_set.tileHeightChars = bad_dimension;
        const vchar64::Result<vchar64::FontImportOutput> height_result = vchar64::convertRasterizedFontToState(bad_height_set, { });
        QVERIFY(!height_result.isOk());
        QCOMPARE(height_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 4. Glyph count exceeding mode tile ceiling: 1025 in Text Hi-Res, 4097 in Bitmap Hi-Res.
    {
        vchar64::RasterizedFontSet text_over;
        text_over.tileWidthChars = 1;
        text_over.tileHeightChars = 1;
        text_over.cellPixelWidth = 8;
        const vchar64::RasterizedGlyphBitmap one_glyph = MakeSyntheticRasterizedGlyph(U'A', 1, 1, 8);
        text_over.glyphs.assign(1025U, one_glyph);
        vchar64::FontImportOptions text_options;
        text_options.characterMode = State::CHARACTER_MODE_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> text_result = vchar64::convertRasterizedFontToState(text_over, text_options);
        QVERIFY(!text_result.isOk());
        QCOMPARE(text_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bitmap_over = text_over;
        bitmap_over.glyphs.assign(4097U, one_glyph);
        vchar64::FontImportOptions bitmap_options;
        bitmap_options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> bitmap_result = vchar64::convertRasterizedFontToState(bitmap_over, bitmap_options);
        QVERIFY(!bitmap_result.isOk());
        QCOMPARE(bitmap_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 5. Wrong cellPixelWidth (4 in Hi-Res, 8 in Multicolor, 0, 16).
    for (const int bad_cell_pixel_width : { 4, 0, 16 }) {
        vchar64::RasterizedFontSet font_set = make_valid_set(false);
        font_set.cellPixelWidth = bad_cell_pixel_width;
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
    for (const int bad_cell_pixel_width : { 8, 0, 16 }) {
        vchar64::RasterizedFontSet font_set = make_valid_set(true);
        font_set.cellPixelWidth = bad_cell_pixel_width;
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 6. Null QImage, wrong QImage::Format, and off-by-1 bitmap dimensions.
    {
        vchar64::RasterizedFontSet null_image_set = make_valid_set();
        null_image_set.glyphs[0].coverage = QImage();
        const vchar64::Result<vchar64::FontImportOutput> null_image_result = vchar64::convertRasterizedFontToState(null_image_set, { });
        QVERIFY(!null_image_result.isOk());
        QCOMPARE(null_image_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet wrong_format_set = make_valid_set();
        wrong_format_set.glyphs[0].coverage = QImage(16, 16, QImage::Format_ARGB32);
        const vchar64::Result<vchar64::FontImportOutput> format_result = vchar64::convertRasterizedFontToState(wrong_format_set, { });
        QVERIFY(!format_result.isOk());
        QCOMPARE(format_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_width_pixels_set = make_valid_set();
        bad_width_pixels_set.glyphs[0].coverage = QImage(15, 16, QImage::Format_Grayscale8);
        const vchar64::Result<vchar64::FontImportOutput> bad_width_result = vchar64::convertRasterizedFontToState(bad_width_pixels_set, { });
        QVERIFY(!bad_width_result.isOk());
        QCOMPARE(bad_width_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_height_pixels_set = make_valid_set();
        bad_height_pixels_set.glyphs[0].coverage = QImage(16, 17, QImage::Format_Grayscale8);
        const vchar64::Result<vchar64::FontImportOutput> bad_height_result = vchar64::convertRasterizedFontToState(bad_height_pixels_set, { });
        QVERIFY(!bad_height_result.isOk());
        QCOMPARE(bad_height_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 7. Valid edge cases: all-blank glyphs & non-BMP char32_t code point.
    {
        vchar64::RasterizedFontSet blank_set;
        blank_set.tileWidthChars = 2;
        blank_set.tileHeightChars = 2;
        blank_set.cellPixelWidth = 8;
        blank_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U' ', 2, 2, 8));
        blank_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'\U0001F600', 2, 2, 8));

        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(blank_set, { });
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        QCOMPARE(result.value().stats.finalCharCount, 1);
        QCOMPARE(result.value().stats.uniqueCharsBeforeMerge, 1);
        QCOMPARE(result.value().state->maxTiles(), 2);
        for (const uint16_t entry : result.value().state->tileTable()) {
            QCOMPARE(entry, uint16_t { 0U });
        }
    }
}

void TestFontImporter::testOpticalAndTrueTypeKerningAssembly()
{
    // 1. Optical auto-kerning (`kOptical`) on 4x4 (32x32 px) Hi-Res synthetic " AVITo".
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 4;
        font_set.tileHeightChars = 4;
        font_set.cellPixelWidth = 8;
        font_set.autoTileWidthChars = 4;

        // Tile 0: ' ' (blank)
        vchar64::RasterizedGlyphBitmap space_glyph = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 8);

        // Tile 1: 'A' (diagonal A spanning x = 3..28, y = 2..29 -> ink 26, leftMargin 3)
        vchar64::RasterizedGlyphBitmap glyph_a = MakeSyntheticRasterizedGlyph(U'A', 4, 4, 8);
        for (int y = 2; y <= 29; ++y) {
            const int inset = ((29 - y) * 10) / 27;
            FillCoverageRect(glyph_a.coverage, 3 + inset, y, 28 - inset, y);
        }

        // Tile 2: 'V' (inverted diagonal V spanning x = 3..28, y = 2..29 -> ink 26, leftMargin 3)
        vchar64::RasterizedGlyphBitmap glyph_v = MakeSyntheticRasterizedGlyph(U'V', 4, 4, 8);
        for (int y = 2; y <= 29; ++y) {
            const int inset = ((y - 2) * 10) / 27;
            FillCoverageRect(glyph_v.coverage, 3 + inset, y, 28 - inset, y);
        }

        // Tile 3: 'I' (narrow vertical bar x = 13..18, y = 2..29 -> ink 6, leftMargin 13)
        vchar64::RasterizedGlyphBitmap glyph_i = MakeSyntheticRasterizedGlyph(U'I', 4, 4, 8);
        FillCoverageRect(glyph_i.coverage, 13, 2, 18, 29);

        // Tile 4: 'T' (crossbar x = 2..29 y = 2..6 + stem x = 13..18 y = 7..29 -> ink 28, leftMargin 2)
        vchar64::RasterizedGlyphBitmap glyph_t = MakeSyntheticRasterizedGlyph(U'T', 4, 4, 8);
        FillCoverageRect(glyph_t.coverage, 2, 2, 29, 6);
        FillCoverageRect(glyph_t.coverage, 13, 7, 18, 29);

        // Tile 5: 'o' (lowercase body x = 7..24, y = 14..29 -> ink 18, leftMargin 7)
        vchar64::RasterizedGlyphBitmap glyph_o = MakeSyntheticRasterizedGlyph(U'o', 4, 4, 8);
        FillCoverageRect(glyph_o.coverage, 7, 14, 24, 29);

        font_set.glyphs.push_back(std::move(space_glyph));
        font_set.glyphs.push_back(std::move(glyph_a));
        font_set.glyphs.push_back(std::move(glyph_v));
        font_set.glyphs.push_back(std::move(glyph_i));
        font_set.glyphs.push_back(std::move(glyph_t));
        font_set.glyphs.push_back(std::move(glyph_o));

        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;
        options.paddingPx = 2;

        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));

        const State& state = *result.value().state;
        const vchar64::FontImportStats& stats = result.value().stats;
        QVERIFY(state.hasFontKerning());
        const vchar64::FontKerningTable& table = state.fontKerning();
        QCOMPARE(table.glyphs.size(), size_t { 6U });
        QCOMPARE(table.defaultTrackingPx, uint8_t { 2U });
        QCOMPARE(table.glyphs[0].codePoint, char32_t { U' ' });
        QCOMPARE(table.glyphs[1].codePoint, char32_t { U'A' });
        QCOMPARE(table.glyphs[2].codePoint, char32_t { U'V' });
        QCOMPARE(table.glyphs[3].codePoint, char32_t { U'I' });
        QCOMPARE(table.glyphs[4].codePoint, char32_t { U'T' });
        QCOMPARE(table.glyphs[5].codePoint, char32_t { U'o' });

        QCOMPARE(table.glyphs[1].leftMargin, int16_t { 3 });
        QCOMPARE(table.glyphs[1].advanceWidth, uint16_t { 28U });
        QCOMPARE(table.glyphs[3].leftMargin, int16_t { 13 });
        QCOMPARE(table.glyphs[3].advanceWidth, uint16_t { 8U });
        QVERIFY(table.glyphs[3].advanceWidth < table.glyphs[1].advanceWidth);
        QVERIFY(table.pairDelta(1U, 2U) < 0); // 'A' + 'V'
        QVERIFY(table.pairDelta(4U, 5U) < 0); // 'T' + 'o'

        QCOMPARE(stats.kerningGlyphCount, 6);
        QCOMPARE(stats.kerningPairCount, static_cast<int>(table.pairs.size()));
        QVERIFY(!stats.kerningPairSearchTruncated);

        // Default EXPORT_FEATURE_KERNING + addresses[5] == 0x5000.
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_KERNING) != 0U);
        QCOMPARE(state.exportProperties().addresses[5], uint16_t { 0x5000U });

        // paddingPx == 0 yields defaultTrackingPx == 0 and flush optical advances (advance == inkWidth).
        vchar64::FontImportOptions flush_options = options;
        flush_options.paddingPx = 0;
        const vchar64::Result<vchar64::FontImportOutput> flush_result = vchar64::convertRasterizedFontToState(font_set, flush_options);
        QVERIFY2(flush_result.isOk(), qPrintable(flush_result.errorMessage()));
        const vchar64::FontKerningTable& flush_table = flush_result.value().state->fontKerning();
        QCOMPARE(flush_table.defaultTrackingPx, uint8_t { 0U });
        QCOMPARE(flush_table.glyphs[1].advanceWidth, uint16_t { 26U });
        QCOMPARE(flush_table.glyphs[3].advanceWidth, uint16_t { 6U });
    }

    // 2. Text Multicolor ordering guard: computeOpticalFontKerning() MUST run AFTER pen_fg = (fg & 7) | 8!
    {
        vchar64::RasterizedFontSet multicolor_set;
        multicolor_set.tileWidthChars = 4;
        multicolor_set.tileHeightChars = 4;
        multicolor_set.cellPixelWidth = 4; // 16 multicolor pixels wide (32 display px)
        multicolor_set.autoTileWidthChars = 4;

        // Tile 0: 'T' in MC coords (mx 1..14 -> display x 2..29, ink = 28 display px; stem mx 6..9).
        vchar64::RasterizedGlyphBitmap glyph_t = MakeSyntheticRasterizedGlyph(U'T', 4, 4, 4);
        FillCoverageRect(glyph_t.coverage, 1, 2, 14, 6, 240U);
        FillCoverageRect(glyph_t.coverage, 6, 7, 9, 29, 240U);

        // Tile 1: 'o' in MC coords (mx 3..11 -> display x 6..23, y 14..29 -> tucks under 'T').
        vchar64::RasterizedGlyphBitmap glyph_o = MakeSyntheticRasterizedGlyph(U'o', 4, 4, 4);
        FillCoverageRect(glyph_o.coverage, 3, 14, 11, 29, 240U);

        multicolor_set.glyphs.push_back(std::move(glyph_t));
        multicolor_set.glyphs.push_back(std::move(glyph_o));

        vchar64::FontImportOptions multicolor_options;
        multicolor_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        multicolor_options.foregroundColor = 1U; // < 8; Stage 2 upgrades to (1 & 7) | 8 = 9.
        multicolor_options.paddingPx = 1; // Odd tracking -> snaps up to even (2) ONLY if MC pen bit 3 is committed first!
        multicolor_options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;

        const vchar64::Result<vchar64::FontImportOutput> multicolor_result = vchar64::convertRasterizedFontToState(multicolor_set, multicolor_options);
        QVERIFY2(multicolor_result.isOk(), qPrintable(multicolor_result.errorMessage()));

        const State& multicolor_state = *multicolor_result.value().state;
        QVERIFY(multicolor_state.shouldBeDisplayedInMulticolor2(0));
        QVERIFY(multicolor_state.shouldBeDisplayedInMulticolor2(1));
        const vchar64::FontKerningTable& multicolor_kerning = multicolor_state.fontKerning();
        // 'T' ink is 28 px; odd tracking 1 snaps to 2 in MC -> advanceWidth == 30 (NOT 29).
        QCOMPARE(multicolor_kerning.glyphs[0].advanceWidth, uint16_t { 30U });
        const int16_t to_delta = multicolor_kerning.pairDelta(0U, 1U);
        QVERIFY(to_delta < 0);
        QCOMPARE(static_cast<int>(to_delta) % 2, 0);
    }

    // 3. TrueType Native (`kTrueType`): monospaced "AIA" alignment invariance across kLeft, kCenter, kRight.
    {
        struct AlignmentFixture {
            vchar64::FontHorizontalAlignment alignment;
            std::array<int, 3> ink_min_x;
        };
        static constexpr std::array<AlignmentFixture, 3> kFixtures = { {
            { vchar64::FontHorizontalAlignment::kLeft, { 0, 0, 0 } },
            { vchar64::FontHorizontalAlignment::kCenter, { 3, 13, 3 } },
            { vchar64::FontHorizontalAlignment::kRight, { 6, 26, 6 } },
        } };
        static constexpr std::array<int, 3> kInkWidths = { 16, 6, 16 };
        static constexpr std::array<int, 3> kNativeLeftBearings = { 2, 7, 2 };
        static constexpr std::array<int, 3> kNativeAdvances = { 20, 20, 20 };
        static constexpr std::array<char32_t, 3> kCodePoints = { U'A', U'I', U'A' };

        for (const AlignmentFixture& fixture : kFixtures) {
            vchar64::RasterizedFontSet font_set;
            font_set.tileWidthChars = 4;
            font_set.tileHeightChars = 4;
            font_set.cellPixelWidth = 8;
            font_set.nativeLeftBearingsPx.assign(kNativeLeftBearings.begin(), kNativeLeftBearings.end());
            font_set.nativeAdvancesPx.assign(kNativeAdvances.begin(), kNativeAdvances.end());

            for (size_t i = 0U; i < 3U; ++i) {
                vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(kCodePoints[i], 4, 4, 8);
                FillCoverageRect(glyph.coverage, fixture.ink_min_x[i], 4, fixture.ink_min_x[i] + kInkWidths[i] - 1, 27);
                font_set.glyphs.push_back(std::move(glyph));
            }

            vchar64::FontImportOptions options;
            options.characterMode = State::CHARACTER_MODE_HIRES;
            options.alignment = fixture.alignment;
            options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

            const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
            QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));

            const vchar64::FontKerningTable& kerning_table = result.value().state->fontKerning();
            QCOMPARE(kerning_table.glyphs.size(), size_t { 3U });
            int cursor_x = 0;
            for (size_t i = 0U; i < 3U; ++i) {
                const int expected_left_margin = fixture.ink_min_x[i] - kNativeLeftBearings[i];
                QCOMPARE(kerning_table.glyphs[i].leftMargin, static_cast<int16_t>(expected_left_margin));
                QCOMPARE(kerning_table.glyphs[i].advanceWidth, uint16_t { 20U });
                // Rendered ink position `(cursor_x - leftMargin) + inkMinX` == `cursor_x + nativeLeftBearing`.
                const int rendered_ink_x = (cursor_x - static_cast<int>(kerning_table.glyphs[i].leftMargin)) + fixture.ink_min_x[i];
                QCOMPARE(rendered_ink_x, cursor_x + kNativeLeftBearings[i]);
                cursor_x += static_cast<int>(kerning_table.glyphs[i].advanceWidth);
            }
            if (fixture.alignment == vchar64::FontHorizontalAlignment::kLeft) {
                // Explicitly confirm negative signed leftMargins under kLeft!
                QCOMPARE(kerning_table.glyphs[0].leftMargin, int16_t { -2 });
                QCOMPARE(kerning_table.glyphs[1].leftMargin, int16_t { -7 });
            }
        }
    }

    // 4. TrueType Native (`kTrueType`): italic negative-lsb 'f' touching x==0 + blank Space via pinned slot 0 + native pairs + truncation flag.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 4;
        font_set.tileHeightChars = 4;
        font_set.cellPixelWidth = 8;

        // Tile 0: Blank Space (all pixels 0 -> all tileTable entries == 0U).
        vchar64::RasterizedGlyphBitmap space_glyph = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 8);
        // Tile 1: Italic 'f' touching left edge x == 0 (optical_ink_min_x == 0, non-blank tileTable != 0U).
        vchar64::RasterizedGlyphBitmap italic_f_glyph = MakeSyntheticRasterizedGlyph(U'f', 4, 4, 8);
        FillCoverageRect(italic_f_glyph.coverage, 0, 2, 10, 29);

        font_set.glyphs.push_back(std::move(space_glyph));
        font_set.glyphs.push_back(std::move(italic_f_glyph));
        font_set.nativeLeftBearingsPx = { -4, -3 };
        font_set.nativeAdvancesPx = { 10, 12 };
        // Unsorted pairs including valid positive/negative, a 0-delta pair, and an out-of-range pair.
        font_set.nativeKerningPairs = {
            vchar64::KerningPair { 1U, 0U, 2 },
            vchar64::KerningPair { 0U, 0U, 0 },
            vchar64::KerningPair { 0U, 99U, -5 },
            vchar64::KerningPair { 0U, 1U, -4 },
        };
        font_set.nativePairSearchTruncated = true;

        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));

        const State& state = *result.value().state;
        const vchar64::FontImportStats& stats = result.value().stats;
        const vchar64::FontKerningTable& kerning_table = state.fontKerning();

        // Blank Space (Tile 0): leftMargin == 0 (ignoring native lsb -4), advanceWidth == 10.
        QCOMPARE(kerning_table.glyphs[0].leftMargin, int16_t { 0 });
        QCOMPARE(kerning_table.glyphs[0].advanceWidth, uint16_t { 10U });

        // Italic 'f' (Tile 1, ink at x == 0): NOT misclassified as blank -> leftMargin == 0 - (-3) == +3, advance == 12!
        QCOMPARE(kerning_table.glyphs[1].leftMargin, int16_t { 3 });
        QCOMPARE(kerning_table.glyphs[1].advanceWidth, uint16_t { 12U });

        // Native pairs normalized, sorted canonically, invalid/zero-delta dropped, truncation propagated.
        QCOMPARE(kerning_table.pairs.size(), size_t { 2U });
        QCOMPARE(kerning_table.pairs[0], (vchar64::KerningPair { 0U, 1U, -4 }));
        QCOMPARE(kerning_table.pairs[1], (vchar64::KerningPair { 1U, 0U, 2 }));
        QCOMPARE(stats.kerningGlyphCount, 2);
        QCOMPARE(stats.kerningPairCount, 2);
        QVERIFY(stats.kerningPairSearchTruncated);

        // Bitmap default ExportProperties includes EXPORT_FEATURE_KERNING and addresses[5] == 0x5000.
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_KERNING) != 0U);
        QCOMPARE(state.exportProperties().addresses[5], uint16_t { 0x5000U });
    }

    // 5. 8-pixel grid alignment (`kEightPxBitmap` and `kEightPxCharCell`) with both Optical and TrueType Native.
    {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 4;
        font_set.tileHeightChars = 4;
        font_set.cellPixelWidth = 8;

        // Tile 0: Space (blank).
        vchar64::RasterizedGlyphBitmap space_glyph = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 8);

        // Tile 1: 'T' left-aligned (crossbar y=0..3 x=0..21, stem y=4..31 x=8..13).
        vchar64::RasterizedGlyphBitmap glyph_t = MakeSyntheticRasterizedGlyph(U'T', 4, 4, 8);
        FillCoverageRect(glyph_t.coverage, 0, 0, 21, 3);
        FillCoverageRect(glyph_t.coverage, 8, 4, 13, 31);

        // Tile 2: 'A' left-aligned with blank cell (0,0) (apex y=0..7 x=8..15, body y=8..31 x=0..21).
        vchar64::RasterizedGlyphBitmap glyph_a = MakeSyntheticRasterizedGlyph(U'A', 4, 4, 8);
        FillCoverageRect(glyph_a.coverage, 8, 0, 15, 7);
        FillCoverageRect(glyph_a.coverage, 0, 8, 21, 31);

        // Tile 3: 'o' left-aligned starting at y=6..31 x=0..15 (occupies sub_y=0 cell, clears y=0..3 pixels).
        vchar64::RasterizedGlyphBitmap glyph_o = MakeSyntheticRasterizedGlyph(U'o', 4, 4, 8);
        FillCoverageRect(glyph_o.coverage, 0, 6, 15, 31);

        font_set.glyphs.push_back(std::move(space_glyph));
        font_set.glyphs.push_back(std::move(glyph_t));
        font_set.glyphs.push_back(std::move(glyph_a));
        font_set.glyphs.push_back(std::move(glyph_o));
        font_set.nativeLeftBearingsPx = { 0, 0, 0, 0 };
        font_set.nativeAdvancesPx = { 10, 23, 22, 16 };
        // Native pairs: ('T','A', -18) should clamp to -8; ('T','o', -10) should be -8 in Bitmap and 0 in Char-Cell;
        // ('A','T', -5) truncates toward zero to 0; ('o','A', +10) snaps to +8.
        font_set.nativeKerningPairs = {
            vchar64::KerningPair { 1U, 2U, -18 },
            vchar64::KerningPair { 1U, 3U, -10 },
            vchar64::KerningPair { 2U, 1U, -5 },
            vchar64::KerningPair { 3U, 2U, 10 },
        };

        // 5a. Optical + kEightPxCharCell.
        vchar64::FontImportOptions optical_cell_options;
        optical_cell_options.characterMode = State::CHARACTER_MODE_HIRES;
        optical_cell_options.paddingPx = 1;
        optical_cell_options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;
        optical_cell_options.kerningGridAlignment = vchar64::FontKerningGridAlignment::kEightPxCharCell;

        const vchar64::Result<vchar64::FontImportOutput> optical_cell_result = vchar64::convertRasterizedFontToState(font_set, optical_cell_options);
        QVERIFY2(optical_cell_result.isOk(), qPrintable(optical_cell_result.errorMessage()));
        const vchar64::FontKerningTable& optical_cell_table = optical_cell_result.value().state->fontKerning();
        QCOMPARE(optical_cell_table.pairDelta(1U, 2U), int16_t { -8 });
        QCOMPARE(optical_cell_table.pairDelta(1U, 3U), int16_t { 0 });

        // 5b. TrueType Native + kEightPxBitmap.
        vchar64::FontImportOptions ttf_bitmap_options;
        ttf_bitmap_options.characterMode = State::CHARACTER_MODE_HIRES;
        ttf_bitmap_options.paddingPx = 1;
        ttf_bitmap_options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;
        ttf_bitmap_options.kerningGridAlignment = vchar64::FontKerningGridAlignment::kEightPxBitmap;

        const vchar64::Result<vchar64::FontImportOutput> ttf_bitmap_result = vchar64::convertRasterizedFontToState(font_set, ttf_bitmap_options);
        QVERIFY2(ttf_bitmap_result.isOk(), qPrintable(ttf_bitmap_result.errorMessage()));
        const vchar64::FontKerningTable& ttf_bitmap_table = ttf_bitmap_result.value().state->fontKerning();
        for (const vchar64::GlyphSpacingMetric& glyph : ttf_bitmap_table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        QCOMPARE(ttf_bitmap_table.pairDelta(1U, 2U), int16_t { -8 });
        QCOMPARE(ttf_bitmap_table.pairDelta(1U, 3U), int16_t { -8 });
        QCOMPARE(ttf_bitmap_table.pairDelta(2U, 1U), int16_t { 0 });
        QCOMPARE(ttf_bitmap_table.pairDelta(3U, 2U), int16_t { 8 });

        // 5c. TrueType Native + kEightPxCharCell: ('T','o') blocked to 0 while ('T','A') keeps -8.
        vchar64::FontImportOptions ttf_cell_options = ttf_bitmap_options;
        ttf_cell_options.kerningGridAlignment = vchar64::FontKerningGridAlignment::kEightPxCharCell;

        const vchar64::Result<vchar64::FontImportOutput> ttf_cell_result = vchar64::convertRasterizedFontToState(font_set, ttf_cell_options);
        QVERIFY2(ttf_cell_result.isOk(), qPrintable(ttf_cell_result.errorMessage()));
        const vchar64::FontKerningTable& ttf_cell_table = ttf_cell_result.value().state->fontKerning();
        for (const vchar64::GlyphSpacingMetric& glyph : ttf_cell_table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        QCOMPARE(ttf_cell_table.pairDelta(1U, 2U), int16_t { -8 });
        QCOMPARE(ttf_cell_table.pairDelta(1U, 3U), int16_t { 0 });
        QCOMPARE(ttf_cell_table.pairDelta(3U, 2U), int16_t { 8 });
    }
}

void TestFontImporter::testTrueTypePixelKerningSnapsToEvenGridInMulticolor()
{
    for (const State::CharacterMode mode : {
             State::CHARACTER_MODE_MULTICOLOR,
             State::CHARACTER_MODE_BITMAP_MULTICOLOR,
         }) {
        vchar64::RasterizedFontSet font_set;
        font_set.tileWidthChars = 4;
        font_set.tileHeightChars = 4;
        font_set.cellPixelWidth = 4;

        // Tile 0: Blank Space (all pixels 0).
        vchar64::RasterizedGlyphBitmap space_glyph = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 4);
        // Tile 1: 'A' with ink starting at mc_x == 0 (optical_ink_min_x == 0).
        vchar64::RasterizedGlyphBitmap glyph_a = MakeSyntheticRasterizedGlyph(U'A', 4, 4, 4);
        FillCoverageRect(glyph_a.coverage, 0, 2, 5, 29);
        // Tile 2: 'B' with ink starting at mc_x == 1 (optical_ink_min_x == 2).
        vchar64::RasterizedGlyphBitmap glyph_b = MakeSyntheticRasterizedGlyph(U'B', 4, 4, 4);
        FillCoverageRect(glyph_b.coverage, 1, 2, 6, 29);
        // Tile 3: 'C' with ink starting at mc_x == 0 (optical_ink_min_x == 0), negative odd lsb -1.
        vchar64::RasterizedGlyphBitmap glyph_c = MakeSyntheticRasterizedGlyph(U'C', 4, 4, 4);
        FillCoverageRect(glyph_c.coverage, 0, 2, 2, 29);
        // Tile 4: 'D' with ink starting at mc_x == 0 (optical_ink_min_x == 0), positive odd lsb +1.
        vchar64::RasterizedGlyphBitmap glyph_d = MakeSyntheticRasterizedGlyph(U'D', 4, 4, 4);
        FillCoverageRect(glyph_d.coverage, 0, 2, 3, 29);

        font_set.glyphs.push_back(std::move(space_glyph));
        font_set.glyphs.push_back(std::move(glyph_a));
        font_set.glyphs.push_back(std::move(glyph_b));
        font_set.glyphs.push_back(std::move(glyph_c));
        font_set.glyphs.push_back(std::move(glyph_d));

        font_set.nativeLeftBearingsPx = { -3, -3, 3, -1, 1 };
        font_set.nativeAdvancesPx = { 1, 11, 511, 6, 8 };
        font_set.nativeKerningPairs = {
            vchar64::KerningPair { 1U, 2U, -1 }, // Snaps to 0 -> dropped
            vchar64::KerningPair { 2U, 1U, 1 }, // Snaps to 0 -> dropped
            vchar64::KerningPair { 1U, 3U, -3 }, // Truncates toward zero -> -2
            vchar64::KerningPair { 3U, 1U, 3 }, // Truncates toward zero -> +2
            vchar64::KerningPair { 2U, 4U, -4 }, // Already even -> -4
        };

        vchar64::FontImportOptions options;
        options.characterMode = mode;
        options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;
        options.kerningGridAlignment = vchar64::FontKerningGridAlignment::kPixel;

        const vchar64::Result<vchar64::FontImportOutput> result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));

        const vchar64::FontKerningTable& table = result.value().state->fontKerning();
        QCOMPARE(table.glyphs.size(), size_t { 5U });
        for (const vchar64::GlyphSpacingMetric& glyph : table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 2, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 2, 0);
            QVERIFY(glyph.advanceWidth >= 2U);
            QVERIFY(glyph.advanceWidth <= static_cast<uint16_t>(vchar64::FontKerningTable::kMaxAdvancePx));
        }

        // Verify exact even-snapped leftMargins and advanceWidths:
        // - Space: leftMargin == 0, advance 1 -> 2
        // - 'A' (min_x=0, lsb=-3 -> -2): leftMargin = 0 - (-2) = +2, advance 11 -> 12
        // - 'B' (min_x=2, lsb=+3 -> +4): leftMargin = 2 - 4 = -2, advance 511 -> 512
        // - 'C' (min_x=0, lsb=-1 -> 0): leftMargin = 0, advance 6 -> 6
        // - 'D' (min_x=0, lsb=+1 -> +2): leftMargin = -2, advance 8 -> 8 (consistent-direction gap preserved)
        QCOMPARE(table.glyphs[0].leftMargin, int16_t { 0 });
        QCOMPARE(table.glyphs[0].advanceWidth, uint16_t { 2U });
        QCOMPARE(table.glyphs[1].leftMargin, int16_t { 2 });
        QCOMPARE(table.glyphs[1].advanceWidth, uint16_t { 12U });
        QCOMPARE(table.glyphs[2].leftMargin, int16_t { -2 });
        QCOMPARE(table.glyphs[2].advanceWidth, uint16_t { 512U });
        QCOMPARE(table.glyphs[3].leftMargin, int16_t { 0 });
        QCOMPARE(table.glyphs[3].advanceWidth, uint16_t { 6U });
        QCOMPARE(table.glyphs[4].leftMargin, int16_t { -2 });
        QCOMPARE(table.glyphs[4].advanceWidth, uint16_t { 8U });

        // Pairs with +/-1 delta dropped; remaining deltas snapped to even multiples of 2.
        QCOMPARE(table.pairs.size(), size_t { 3U });
        QCOMPARE(table.pairDelta(1U, 2U), int16_t { 0 });
        QCOMPARE(table.pairDelta(2U, 1U), int16_t { 0 });
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -2 });
        QCOMPARE(table.pairDelta(3U, 1U), int16_t { 2 });
        QCOMPARE(table.pairDelta(2U, 4U), int16_t { -4 });
        for (const vchar64::KerningPair& pair : table.pairs) {
            QCOMPARE(static_cast<int>(pair.deltaPx) % 2, 0);
            QVERIFY(pair.deltaPx != 0);
        }
    }
}

QTEST_GUILESS_MAIN(TestFontImporter)
#include "tst_fontimporter.moc"
