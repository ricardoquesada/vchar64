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
    for (int ly = 0; ly < 8; ++ly) {
        uint8_t* const row = coverage.scanLine(base_y + ly) + base_x;
        const uint8_t byte_val = pattern[static_cast<size_t>(ly)];
        for (int lx = 0; lx < 8; ++lx) {
            const bool bit_set = ((static_cast<unsigned int>(byte_val) >> static_cast<unsigned int>(7 - lx)) & 0x01U) != 0U;
            row[lx] = bit_set ? 255U : 0U;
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
    constexpr std::array<uint8_t, 4> kPenCoverages = { 0U, 80U, 150U, 240U };
    const int base_x = cell_x * 4;
    const int base_y = cell_y * 8;
    for (int ly = 0; ly < 8; ++ly) {
        uint8_t* const row = coverage.scanLine(base_y + ly) + base_x;
        const uint8_t byte_val = pattern[static_cast<size_t>(ly)];
        for (int lx = 0; lx < 4; ++lx) {
            const unsigned int shift = static_cast<unsigned int>(6 - (lx * 2));
            const size_t pen = static_cast<size_t>((static_cast<unsigned int>(byte_val) >> shift) & 0x03U);
            row[lx] = kPenCoverages[pen];
        }
    }
}

// Creates a zero-initialized synthetic `RasterizedGlyphBitmap`.
[[nodiscard]] vchar64::RasterizedGlyphBitmap MakeSyntheticRasterizedGlyph(
    char32_t code_point,
    int tile_w,
    int tile_h,
    int cell_px_w)
{
    vchar64::RasterizedGlyphBitmap glyph;
    glyph.codePoint = code_point;
    glyph.coverage = QImage(tile_w * cell_px_w, tile_h * 8, QImage::Format_Grayscale8);
    glyph.coverage.fill(0);
    glyph.clipped = false;
    return glyph;
}

// Encodes `index` (1..65535) into a non-blank 8-byte pattern where distinct indices differ
// across 4 duplicated rows (minimum pairwise Hamming distance >= 4 bits in 1bpp).
[[nodiscard]] State::CharGlyph MakeWellSpacedPattern(uint32_t index) noexcept
{
    const uint8_t lo = static_cast<uint8_t>(index & 0xFFU);
    const uint8_t hi = static_cast<uint8_t>(((index >> 8U) & 0x7FU) | 0x80U);
    return State::CharGlyph { lo, lo, lo, lo, hi, hi, hi, hi };
}

// Builds a synthetic `RasterizedFontSet` with `unique_non_blank_cells` distinct non-blank
// cells packed across `glyph_count` tiles of size `tile_w x tile_h` (trailing cells left blank).
// When `include_hamming1_pair` is true and `unique_non_blank_cells >= 2`, the final non-blank
// cell is a 1-bit mutation of the preceding cell so force-fit merging merges them deterministically.
[[nodiscard]] vchar64::RasterizedFontSet MakeUniqueCellFontSet(
    int tile_w,
    int tile_h,
    bool is_multicolor,
    int unique_non_blank_cells,
    bool include_hamming1_pair = false)
{
    const int cell_px_w = is_multicolor ? 4 : 8;
    const int tile_area = tile_w * tile_h;
    const int glyph_count = std::max(1, (unique_non_blank_cells + tile_area) / tile_area);

    vchar64::RasterizedFontSet set;
    set.tileWidthChars = tile_w;
    set.tileHeightChars = tile_h;
    set.cellPixelWidth = cell_px_w;
    set.autoTileWidthChars = tile_w;
    set.resolvedPixelSize = tile_h * 8;
    set.glyphs.reserve(static_cast<size_t>(glyph_count));

    int placed = 0;
    for (int tile_index = 0; tile_index < glyph_count; ++tile_index) {
        const char32_t cp = (tile_index == 0)
            ? U' '
            : static_cast<char32_t>(U'A' + static_cast<char32_t>(tile_index % 26));
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(cp, tile_w, tile_h, cell_px_w);
        for (int cy = 0; cy < tile_h; ++cy) {
            for (int cx = 0; cx < tile_w; ++cx) {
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
                    StampTwoBppCell(glyph.coverage, cx, cy, pattern);
                } else {
                    StampOneBppCell(glyph.coverage, cx, cy, pattern);
                }
                ++placed;
            }
        }
        set.glyphs.push_back(std::move(glyph));
    }
    return set;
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
            const int pa = static_cast<int>((static_cast<unsigned int>(lhs[row]) >> shift) & 0x03U);
            const int pb = static_cast<int>((static_cast<unsigned int>(rhs[row]) >> shift) & 0x03U);
            const int delta = pa - pb;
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

    const QString alnum = vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kAlphanumeric);
    QCOMPARE(alnum.size(), 47);
    QCOMPARE(alnum.at(0), QChar(u' '));
    QCOMPARE(alnum, QStringLiteral(" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?-:'\"()"));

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
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 1;
        set.tileHeightChars = 1;
        set.cellPixelWidth = 8;
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(U'A', 1, 1, 8);
        const std::array<uint8_t, 8> row0 = { 0U, 127U, 128U, 255U, 128U, 127U, 1U, 254U };
        uint8_t* const line = glyph.coverage.scanLine(0);
        std::copy_n(row0.data(), 8U, line);
        set.glyphs.push_back(std::move(glyph));

        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.threshold = 128;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const int char_idx = res.value().state->getTileCharIndex(0, 0, 0);
        QCOMPARE(char_idx, 1);
        QCOMPARE(res.value().state->getCharAtIndex(char_idx)[0], uint8_t { 0x39U });

        // threshold == 1: v == 0 -> bit 0, v == 1 -> bit 1.
        opts.threshold = 1;
        const vchar64::Result<vchar64::FontImportOutput> res_t1 = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(res_t1.isOk());
        QCOMPARE(res_t1.value().state->getCharAtIndex(1)[0], uint8_t { 0x7FU });

        // Out-of-range threshold == 0 clamps to 1 (v == 0 stays 0).
        opts.threshold = 0;
        const vchar64::Result<vchar64::FontImportOutput> res_t0 = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(res_t0.isOk());
        QCOMPARE(res_t0.value().state->getCharAtIndex(1)[0], uint8_t { 0x7FU });

        // threshold == 255: v == 254 -> 0, v == 255 -> 1 (only bit 4 set -> 0x10U).
        opts.threshold = 255;
        const vchar64::Result<vchar64::FontImportOutput> res_t255 = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(res_t255.isOk());
        QCOMPARE(res_t255.value().state->getCharAtIndex(1)[0], uint8_t { 0x10U });

        // Out-of-range threshold == 300 clamps to 255.
        opts.threshold = 300;
        const vchar64::Result<vchar64::FontImportOutput> res_t300 = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(res_t300.isOk());
        QCOMPARE(res_t300.value().state->getCharAtIndex(1)[0], uint8_t { 0x10U });
    }

    // 2. Blank slot 0 pinning, exact dedup & 1:1 non-deduplicated tiles + VIC-II pens.
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 2;
        set.tileHeightChars = 2;
        set.cellPixelWidth = 8;

        const State::CharGlyph solid { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
        const State::CharGlyph striped { 0xAAU, 0x55U, 0xAAU, 0x55U, 0xAAU, 0x55U, 0xAAU, 0x55U };

        // Glyph 0: all solid (no blank cells!).
        vchar64::RasterizedGlyphBitmap g0 = MakeSyntheticRasterizedGlyph(U'O', 2, 2, 8);
        for (int cy = 0; cy < 2; ++cy) {
            for (int cx = 0; cx < 2; ++cx) {
                StampOneBppCell(g0.coverage, cx, cy, solid);
            }
        }
        // Glyph 1: identical to glyph 0 (must NOT be deduplicated as a tile).
        vchar64::RasterizedGlyphBitmap g1 = g0;
        g1.codePoint = U'0';

        // Glyph 2: top row blank, bottom row striped.
        vchar64::RasterizedGlyphBitmap g2 = MakeSyntheticRasterizedGlyph(U'=', 2, 2, 8);
        StampOneBppCell(g2.coverage, 0, 1, striped);
        StampOneBppCell(g2.coverage, 1, 1, striped);

        // Glyph 3: all blank Space.
        vchar64::RasterizedGlyphBitmap g3 = MakeSyntheticRasterizedGlyph(U' ', 2, 2, 8);

        set.glyphs.push_back(std::move(g0));
        set.glyphs.push_back(std::move(g1));
        set.glyphs.push_back(std::move(g2));
        set.glyphs.push_back(std::move(g3));

        // Text Hi-Res verification.
        vchar64::FontImportOptions hr_opts;
        hr_opts.characterMode = State::CHARACTER_MODE_HIRES;
        hr_opts.backgroundColor = 6U;
        hr_opts.foregroundColor = 1U;
        const vchar64::Result<vchar64::FontImportOutput> hr_res = vchar64::convertRasterizedFontToState(set, hr_opts);
        QVERIFY2(hr_res.isOk(), qPrintable(hr_res.errorMessage()));

        const State& hr_state = *hr_res.value().state;
        const vchar64::FontImportStats& hr_stats = hr_res.value().stats;
        QCOMPARE(hr_state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(hr_state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(hr_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(hr_state.getGlobalColorForPen(State::PEN_FOREGROUND), 1);
        QCOMPARE(hr_state.charset().size(), static_cast<size_t>(2048U));
        QVERIFY(hr_state.screenColorMaps().empty());
        QVERIFY(hr_state.getLoadedFilename().isEmpty());
        QVERIFY(hr_state.getSavedFilename().isEmpty());

        // Blank slot 0 is pinned even though glyph 0 had no blank cells.
        for (size_t byte_idx = 0U; byte_idx < 8U; ++byte_idx) {
            QCOMPARE(hr_state.charset()[byte_idx], uint8_t { 0x00U });
        }
        // Only 3 unique glyphs total: blank (0), solid (1), striped (2).
        QCOMPARE(hr_stats.uniqueCharsBeforeMerge, 3);
        QCOMPARE(hr_stats.finalCharCount, 3);
        QCOMPARE(hr_state.maxTiles(), 4);

        // Tiles 0 and 1 remain distinct tile indices referencing the same deduplicated solid char (1).
        for (int cy = 0; cy < 2; ++cy) {
            for (int cx = 0; cx < 2; ++cx) {
                QCOMPARE(hr_state.getTileCharIndex(0, cx, cy), 1);
                QCOMPARE(hr_state.getTileCharIndex(1, cx, cy), 1);
                QCOMPARE(hr_state.getTileCharIndex(3, cx, cy), 0);
            }
        }
        QCOMPARE(hr_state.getTileCharIndex(2, 0, 0), 0);
        QCOMPARE(hr_state.getTileCharIndex(2, 1, 0), 0);
        QCOMPARE(hr_state.getTileCharIndex(2, 0, 1), 2);
        QCOMPARE(hr_state.getTileCharIndex(2, 1, 1), 2);

        // Bitmap Hi-Res verification.
        vchar64::FontImportOptions bm_opts;
        bm_opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        bm_opts.backgroundColor = 6U;
        bm_opts.foregroundColor = 14U;
        const vchar64::Result<vchar64::FontImportOutput> bm_res = vchar64::convertRasterizedFontToState(set, bm_opts);
        QVERIFY2(bm_res.isOk(), qPrintable(bm_res.errorMessage()));

        const State& bm_state = *bm_res.value().state;
        const vchar64::FontImportStats& bm_stats = bm_res.value().stats;
        QCOMPARE(bm_state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(bm_state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(bm_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(bm_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(bm_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
        QCOMPARE(bm_state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(bm_state.charset().size(), static_cast<size_t>(std::max(1, bm_stats.finalCharCount)) * 8U);
        QVERIFY(!bm_state.tileScreenColors().empty());
        for (int tile_idx = 0; tile_idx < bm_state.maxTiles(); ++tile_idx) {
            QCOMPARE(bm_state.tileScreenColors()[static_cast<size_t>(tile_idx)], uint8_t { 0xE6U });
            QCOMPARE(bm_state.getScreenColorForTile(tile_idx), uint8_t { 0xE6U });
        }
        QCOMPARE(bm_state.screenColorMaps().size(), static_cast<size_t>(1U));
        for (const uint8_t entry : bm_state.screenColorMaps()[0]) {
            QCOMPARE(entry, uint8_t { 0xE6U });
        }
        QVERIFY(bm_state.getLoadedFilename().isEmpty());
        QVERIFY(bm_state.getSavedFilename().isEmpty());
    }
}

void TestFontImporter::testTwoBppMulticolorAndBitmapMulticolorRampAndThresholdEdge()
{
    // 1. Exact 4-shade ramp cutpoints at threshold == 128 ({c1=64, c2=128, c3=191}).
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 1;
        set.tileHeightChars = 1;
        set.cellPixelWidth = 4;

        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(U'M', 1, 1, 4);
        const std::array<uint8_t, 4> r0 = { 0U, 63U, 64U, 127U };
        const std::array<uint8_t, 4> r1 = { 128U, 190U, 191U, 255U };
        const std::array<uint8_t, 4> r2 = { 0U, 64U, 128U, 191U };
        std::copy_n(r0.data(), 4U, glyph.coverage.scanLine(0));
        std::copy_n(r1.data(), 4U, glyph.coverage.scanLine(1));
        std::copy_n(r2.data(), 4U, glyph.coverage.scanLine(2));
        set.glyphs.push_back(std::move(glyph));

        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.threshold = 128;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const uint8_t* const ch = res.value().state->getCharAtIndex(1);
        QCOMPARE(ch[0], uint8_t { 0x05U });
        QCOMPARE(ch[1], uint8_t { 0xAFU });
        QCOMPARE(ch[2], uint8_t { 0x1BU });
    }

    // 2. CRITICAL threshold == 1 (and clamped 0) zero-coverage guard + threshold == 255.
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 1;
        set.tileHeightChars = 1;
        set.cellPixelWidth = 4;

        vchar64::RasterizedGlyphBitmap g_blank = MakeSyntheticRasterizedGlyph(U' ', 1, 1, 4);
        vchar64::RasterizedGlyphBitmap g_edge = MakeSyntheticRasterizedGlyph(U'E', 1, 1, 4);
        const std::array<uint8_t, 4> row_t1 = { 0U, 1U, 127U, 255U };
        const std::array<uint8_t, 4> row_t255 = { 0U, 126U, 127U, 255U };
        std::copy_n(row_t1.data(), 4U, g_edge.coverage.scanLine(0));
        std::copy_n(row_t255.data(), 4U, g_edge.coverage.scanLine(1));

        set.glyphs.push_back(std::move(g_blank));
        set.glyphs.push_back(std::move(g_edge));

        // threshold == 1: all-zero row MUST stay pen 00 (0x00U), never pen 01!
        for (const int test_threshold : { 1, 0 }) {
            vchar64::FontImportOptions opts;
            opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            opts.threshold = test_threshold;
            const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
            QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
            QCOMPARE(res.value().state->getTileCharIndex(0, 0, 0), 0);
            const uint8_t* const blank_bytes = res.value().state->getCharAtIndex(0);
            for (int r = 0; r < 8; ++r) {
                QCOMPARE(blank_bytes[r], uint8_t { 0x00U });
            }
            const int edge_idx = res.value().state->getTileCharIndex(1, 0, 0);
            QCOMPARE(edge_idx, 1);
            // {0, 1, 127, 255} with c1=1, c2=1, c3=128 -> 00_10_10_11 = 0x2BU.
            QCOMPARE(res.value().state->getCharAtIndex(edge_idx)[0], uint8_t { 0x2BU });
            // Rows 2..7 are all zero -> 0x00U.
            QCOMPARE(res.value().state->getCharAtIndex(edge_idx)[2], uint8_t { 0x00U });
        }

        // threshold == 255: c1=127, c2=255, c3=255 -> {0, 126, 127, 255} == 00_00_01_11 = 0x07U.
        vchar64::FontImportOptions opts_255;
        opts_255.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts_255.threshold = 255;
        const vchar64::Result<vchar64::FontImportOutput> res_255 = vchar64::convertRasterizedFontToState(set, opts_255);
        QVERIFY2(res_255.isOk(), qPrintable(res_255.errorMessage()));
        const int edge_idx = res_255.value().state->getTileCharIndex(1, 0, 0);
        QCOMPARE(res_255.value().state->getCharAtIndex(edge_idx)[1], uint8_t { 0x07U });
    }

    // 3. Text Multicolor vs Bitmap Multicolor VIC-II pens & bit-3 Color RAM behavior.
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 1;
        set.tileHeightChars = 1;
        set.cellPixelWidth = 4;
        set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'A', 1, 1, 4));

        // Text Multicolor with fg = 1 -> (1 & 7) | 8 = 9; fg = 15 -> (15 & 7) | 8 = 15.
        for (const std::pair<uint8_t, int>& fg_case : std::array<std::pair<uint8_t, int>, 2> { { { 1U, 9 }, { 15U, 15 } } }) {
            vchar64::FontImportOptions mc_opts;
            mc_opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            mc_opts.backgroundColor = 0U;
            mc_opts.multicolor1Color = 11U;
            mc_opts.multicolor2Color = 12U;
            mc_opts.foregroundColor = fg_case.first;
            const vchar64::Result<vchar64::FontImportOutput> mc_res = vchar64::convertRasterizedFontToState(set, mc_opts);
            QVERIFY2(mc_res.isOk(), qPrintable(mc_res.errorMessage()));
            const State& mc_state = *mc_res.value().state;
            QCOMPARE(mc_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
            QCOMPARE(mc_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
            QCOMPARE(mc_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 12);
            QCOMPARE(mc_state.getGlobalColorForPen(State::PEN_FOREGROUND), fg_case.second);
            QVERIFY(mc_state.shouldBeDisplayedInMulticolor2(0));
            QVERIFY(mc_state.screenColorMaps().empty());
        }

        // Bitmap Multicolor with fg = 2 -> preserves full 4-bit color (2) without | 0x08U.
        vchar64::FontImportOptions bmc_opts;
        bmc_opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        bmc_opts.backgroundColor = 0U;
        bmc_opts.multicolor1Color = 11U;
        bmc_opts.multicolor2Color = 12U;
        bmc_opts.foregroundColor = 2U;
        const vchar64::Result<vchar64::FontImportOutput> bmc_res = vchar64::convertRasterizedFontToState(set, bmc_opts);
        QVERIFY2(bmc_res.isOk(), qPrintable(bmc_res.errorMessage()));
        const State& bmc_state = *bmc_res.value().state;
        QCOMPARE(bmc_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(bmc_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
        QCOMPARE(bmc_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 12);
        QCOMPARE(bmc_state.getGlobalColorForPen(State::PEN_FOREGROUND), 2);
        QVERIFY(!bmc_state.tileScreenColors().empty());
        for (int tile_idx = 0; tile_idx < bmc_state.maxTiles(); ++tile_idx) {
            QCOMPARE(bmc_state.tileScreenColors()[static_cast<size_t>(tile_idx)], uint8_t { 0xBCU });
            QCOMPARE(bmc_state.getScreenColorForTile(tile_idx), uint8_t { 0xBCU });
        }
        QCOMPARE(bmc_state.screenColorMaps().size(), static_cast<size_t>(1U));
        for (const uint8_t entry : bmc_state.screenColorMaps()[0]) {
            QCOMPARE(entry, uint8_t { 0xBCU });
        }
    }
}

void TestFontImporter::testOverBudgetClampingAndOptInForceFitMerger()
{
    // 1. Text Hi-Res > 256 unique cells (320 non-blank + blank = 321) with a Hamming-1 pair.
    {
        const vchar64::RasterizedFontSet set = MakeUniqueCellFontSet(4, 4, false, 320, true);

        // Clamp mode (forceFitCharLimit = false).
        vchar64::FontImportOptions clamp_opts;
        clamp_opts.characterMode = State::CHARACTER_MODE_HIRES;
        clamp_opts.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_res = vchar64::convertRasterizedFontToState(set, clamp_opts);
        QVERIFY2(clamp_res.isOk(), qPrintable(clamp_res.errorMessage()));

        const State& clamp_state = *clamp_res.value().state;
        const vchar64::FontImportStats& clamp_stats = clamp_res.value().stats;
        QCOMPARE(clamp_stats.exceededCharLimit, true);
        QCOMPARE(clamp_stats.uniqueCharsBeforeMerge, 321);
        QCOMPARE(clamp_stats.finalCharCount, 256);
        QCOMPARE(clamp_stats.charLimit, 256);
        QCOMPARE(clamp_stats.mergedCharsCount, 0);
        QCOMPARE(clamp_state.charset().size(), static_cast<size_t>(2048U));
        for (size_t b = 0U; b < 8U; ++b) {
            QCOMPARE(clamp_state.charset()[b], uint8_t { 0x00U });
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
        vchar64::FontImportOptions fit_opts = clamp_opts;
        fit_opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> fit_res = vchar64::convertRasterizedFontToState(set, fit_opts);
        QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));

        const State& fit_state = *fit_res.value().state;
        const vchar64::FontImportStats& fit_stats = fit_res.value().stats;
        QCOMPARE(fit_stats.exceededCharLimit, false);
        QCOMPARE(fit_stats.finalCharCount, 256);
        QCOMPARE(fit_stats.mergedCharsCount, 65);
        for (size_t b = 0U; b < 8U; ++b) {
            QCOMPARE(fit_state.charset()[b], uint8_t { 0x00U });
        }
        for (const uint16_t entry : fit_state.tileTable()) {
            QVERIFY(entry < 256U);
        }
        // Blank trailing cell still maps to pinned blank slot 0.
        QCOMPARE(fit_state.tileTable()[320], uint16_t { 0U });
        // Hamming-1 pair at indices 318 and 319 must collapse to the exact same char index.
        QCOMPARE(fit_state.tileTable()[318], fit_state.tileTable()[319]);
    }

    // 2. Text Multicolor > 256 (300 unique non-blank 2bpp cells).
    {
        const vchar64::RasterizedFontSet set = MakeUniqueCellFontSet(4, 4, true, 300);

        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(clamp_res.isOk(), qPrintable(clamp_res.errorMessage()));
        QCOMPARE(clamp_res.value().stats.exceededCharLimit, true);
        QCOMPARE(clamp_res.value().stats.finalCharCount, 256);
        for (const uint16_t entry : clamp_res.value().state->tileTable()) {
            QVERIFY(entry <= 255U);
        }

        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> fit_res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));
        QCOMPARE(fit_res.value().stats.exceededCharLimit, false);
        QCOMPARE(fit_res.value().stats.finalCharCount, 256);
        QCOMPARE(fit_res.value().stats.mergedCharsCount, 45);
        for (size_t b = 0U; b < 8U; ++b) {
            QCOMPARE(fit_res.value().state->charset()[b], uint8_t { 0x00U });
        }
        QCOMPARE(fit_res.value().state->tileTable()[300], uint16_t { 0U });
    }

    // 3. Bitmap Hi-Res (4,200 unique 1bpp cells) & Bitmap Multicolor (4,200 unique 2bpp cells).
    for (const State::CharacterMode mode : { State::CHARACTER_MODE_BITMAP_HIRES, State::CHARACTER_MODE_BITMAP_MULTICOLOR }) {
        const bool is_mc = (mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        const vchar64::RasterizedFontSet set = MakeUniqueCellFontSet(16, 16, is_mc, 4200);

        vchar64::FontImportOptions opts;
        opts.characterMode = mode;
        opts.forceFitCharLimit = false;
        const vchar64::Result<vchar64::FontImportOutput> clamp_res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(clamp_res.isOk(), qPrintable(clamp_res.errorMessage()));
        QCOMPARE(clamp_res.value().stats.charLimit, 4096);
        QCOMPARE(clamp_res.value().stats.finalCharCount, 4096);
        QCOMPARE(clamp_res.value().stats.exceededCharLimit, true);
        for (const uint16_t entry : clamp_res.value().state->tileTable()) {
            QVERIFY(entry <= 4095U);
        }

        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> fit_res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));
        QCOMPARE(fit_res.value().stats.exceededCharLimit, false);
        QCOMPARE(fit_res.value().stats.finalCharCount, 4096);
        QCOMPARE(fit_res.value().stats.mergedCharsCount, 105);
        for (size_t b = 0U; b < 8U; ++b) {
            QCOMPARE(fit_res.value().state->charset()[b], uint8_t { 0x00U });
        }
        QCOMPARE(fit_res.value().state->tileTable()[4200], uint16_t { 0U });
    }

    // 4. Exact boundary: 256 unique including blank (255 non-blank + blank) in Text Hi-Res.
    {
        const vchar64::RasterizedFontSet set = MakeUniqueCellFontSet(4, 4, false, 255);
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(res.value().stats.uniqueCharsBeforeMerge, 256);
        QCOMPARE(res.value().stats.finalCharCount, 256);
        QCOMPARE(res.value().stats.exceededCharLimit, false);
        QCOMPARE(res.value().stats.mergedCharsCount, 0);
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
    constexpr int kPreCluster = 64;
    constexpr int kTarget = 32;

    std::vector<State::CharGlyph> glyphs(static_cast<size_t>(kItemCount));
    std::vector<uint64_t> bits(static_cast<size_t>(kItemCount), 0ULL);
    std::vector<int> base_weights(static_cast<size_t>(kItemCount), 1);

    uint64_t lcg = 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < kItemCount; ++i) {
        if (i == 0) {
            glyphs[0] = State::CharGlyph { };
            base_weights[0] = 50000;
        } else {
            for (size_t row = 0U; row < 8U; ++row) {
                lcg = (lcg * 6364136223846793005ULL) + 1442695040888963407ULL;
                glyphs[static_cast<size_t>(i)][row] = static_cast<uint8_t>((lcg >> 40U) & 0xFFU);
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
        std::vector<int> w_ref = base_weights;
        std::vector<int> w_pruned = base_weights;
        std::vector<int> surv_ref;
        std::vector<int> surv_pruned;

        const auto hamming = [&](int a, int b) -> double {
            return static_cast<double>(std::popcount(bits[static_cast<size_t>(a)] ^ bits[static_cast<size_t>(b)]));
        };

        const std::vector<int> remap_ref = vchar64::mergeItemsToBudget(
            w_ref,
            kPreCluster,
            kTarget,
            hamming,
            surv_ref);
        const std::vector<int> remap_pruned = vchar64::mergeItemsToBudget(
            w_pruned,
            kPreCluster,
            kTarget,
            hamming,
            surv_pruned,
            hamming);

        QCOMPARE(surv_pruned.size(), static_cast<size_t>(kTarget));
        QCOMPARE(surv_pruned, surv_ref);
        QCOMPARE(remap_pruned, remap_ref);
        QCOMPARE(w_pruned, w_ref);
    }

    // 2bpp dataset equivalence.
    {
        std::vector<int> w_ref = base_weights;
        std::vector<int> w_pruned = base_weights;
        std::vector<int> surv_ref;
        std::vector<int> surv_pruned;

        const auto sq_err = [&](int a, int b) -> double {
            return ReferenceTwoBppSquaredError(
                glyphs[static_cast<size_t>(a)],
                glyphs[static_cast<size_t>(b)]);
        };
        const auto lb_fn = [&](int a, int b) -> double {
            return ReferenceTwoBppLowerBound(
                bits[static_cast<size_t>(a)],
                bits[static_cast<size_t>(b)]);
        };

        const std::vector<int> remap_ref = vchar64::mergeItemsToBudget(
            w_ref,
            kPreCluster,
            kTarget,
            sq_err,
            surv_ref);
        const std::vector<int> remap_pruned = vchar64::mergeItemsToBudget(
            w_pruned,
            kPreCluster,
            kTarget,
            sq_err,
            surv_pruned,
            lb_fn);

        QCOMPARE(surv_pruned.size(), static_cast<size_t>(kTarget));
        QCOMPARE(surv_pruned, surv_ref);
        QCOMPARE(remap_pruned, remap_ref);
        QCOMPARE(w_pruned, w_ref);
    }
}

void TestFontImporter::testHuge32x32TilesSpecimenScrollerMapsAndV6RoundTrip()
{
    // 1. 10 synthetic 32x32 Bitmap Hi-Res glyphs with Space at index 3.
    vchar64::RasterizedFontSet set;
    set.tileWidthChars = 32;
    set.tileHeightChars = 32;
    set.cellPixelWidth = 8;
    set.autoTileWidthChars = 32;
    set.resolvedPixelSize = 250;

    for (int i = 0; i < 10; ++i) {
        const char32_t cp = (i == 3) ? U' ' : static_cast<char32_t>(U'A' + static_cast<char32_t>(i));
        vchar64::RasterizedGlyphBitmap glyph = MakeSyntheticRasterizedGlyph(cp, 32, 32, 8);
        if (i != 3) {
            // Stamp distinct corner cells at (0,0), (31,0), (0,31), (31,31).
            StampOneBppCell(glyph.coverage, 0, 0, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 1)));
            StampOneBppCell(glyph.coverage, 31, 0, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 2)));
            StampOneBppCell(glyph.coverage, 0, 31, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 3)));
            StampOneBppCell(glyph.coverage, 31, 31, MakeWellSpacedPattern(static_cast<uint32_t>((i * 4) + 4)));
        }
        set.glyphs.push_back(std::move(glyph));
    }

    // kSpecimenGrid with Space at index 3: cols = min(10, max(4, 40/32)) = 4, rows = 3.
    vchar64::FontImportOptions bm_opts;
    bm_opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
    bm_opts.mapLayout = vchar64::FontMapLayout::kSpecimenGrid;
    bm_opts.backgroundColor = 0U;
    bm_opts.foregroundColor = 1U;
    const vchar64::Result<vchar64::FontImportOutput> spec_res = vchar64::convertRasterizedFontToState(set, bm_opts);
    QVERIFY2(spec_res.isOk(), qPrintable(spec_res.errorMessage()));

    const State& spec_state = *spec_res.value().state;
    QCOMPARE(spec_state.tileProperties().size, QSize(32, 32));
    QCOMPARE(spec_state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(spec_state.tileProperties().tileCount, 10);
    QCOMPARE(spec_state.tileTable().size(), static_cast<size_t>(10U * 1024U));
    QCOMPARE(spec_state.mapSize(), QSize(4, 3));
    for (int i = 0; i < 10; ++i) {
        QCOMPARE(spec_state.map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
    }
    QCOMPARE(spec_state.map()[10], uint16_t { 3U });
    QCOMPARE(spec_state.map()[11], uint16_t { 3U });

    // Bitmap ExportProperties default: CHARSET | TILES | MAP | SCREEN_COLORS | KERNING (0x01C3).
    const uint16_t expected_bm_features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET
        | State::EXPORT_FEATURE_TILES
        | State::EXPORT_FEATURE_MAP
        | State::EXPORT_FEATURE_SCREEN_COLORS
        | State::EXPORT_FEATURE_KERNING);
    QCOMPARE(expected_bm_features, uint16_t { 0x01C3U });
    QCOMPARE(spec_state.exportProperties().features, expected_bm_features);

    // Repeat with NO Space codePoint in glyphs: trailing cells fall back to 0.
    vchar64::RasterizedFontSet no_space_set = set;
    no_space_set.glyphs[3].codePoint = U'X';
    const vchar64::Result<vchar64::FontImportOutput> no_space_res = vchar64::convertRasterizedFontToState(no_space_set, bm_opts);
    QVERIFY(no_space_res.isOk());
    QCOMPARE(no_space_res.value().state->map()[10], uint16_t { 0U });
    QCOMPARE(no_space_res.value().state->map()[11], uint16_t { 0U });

    // Repeat with 3 glyphs (N < 4): cols == 3, rows == 1, zero trailing cells.
    vchar64::RasterizedFontSet small_set = set;
    small_set.glyphs.resize(3);
    const vchar64::Result<vchar64::FontImportOutput> small_res = vchar64::convertRasterizedFontToState(small_set, bm_opts);
    QVERIFY(small_res.isOk());
    QCOMPARE(small_res.value().state->mapSize(), QSize(3, 1));
    QCOMPARE(small_res.value().state->map(), (State::MapBuffer { 0U, 1U, 2U }));

    // Repeat with 47 glyphs at 4x4: cols == 10, rows == 5, cells 47..49 == Space tile index (5).
    {
        vchar64::RasterizedFontSet alnum_set;
        alnum_set.tileWidthChars = 4;
        alnum_set.tileHeightChars = 4;
        alnum_set.cellPixelWidth = 8;
        for (int i = 0; i < 47; ++i) {
            const char32_t cp = (i == 5) ? U' ' : static_cast<char32_t>(U'!' + static_cast<char32_t>(i));
            alnum_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(cp, 4, 4, 8));
        }
        vchar64::FontImportOptions text_opts;
        text_opts.characterMode = State::CHARACTER_MODE_HIRES;
        text_opts.mapLayout = vchar64::FontMapLayout::kSpecimenGrid;
        const vchar64::Result<vchar64::FontImportOutput> alnum_res = vchar64::convertRasterizedFontToState(alnum_set, text_opts);
        QVERIFY(alnum_res.isOk());
        QCOMPARE(alnum_res.value().state->mapSize(), QSize(10, 5));
        for (int i = 0; i < 47; ++i) {
            QCOMPARE(alnum_res.value().state->map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
        }
        QCOMPARE(alnum_res.value().state->map()[47], uint16_t { 5U });
        QCOMPARE(alnum_res.value().state->map()[48], uint16_t { 5U });
        QCOMPARE(alnum_res.value().state->map()[49], uint16_t { 5U });

        // Text ExportProperties default: CHARSET | TILES | MAP | KERNING (0x0143).
        const uint16_t expected_text_features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_KERNING);
        QCOMPARE(expected_text_features, uint16_t { 0x0143U });
        QCOMPARE(alnum_res.value().state->exportProperties().features, expected_text_features);
    }

    // kSingleScrollerRow: mapSize == QSize(10, 1), cells 0..9 == 0..9.
    {
        vchar64::FontImportOptions row_opts = bm_opts;
        row_opts.mapLayout = vchar64::FontMapLayout::kSingleScrollerRow;
        const vchar64::Result<vchar64::FontImportOutput> row_res = vchar64::convertRasterizedFontToState(set, row_opts);
        QVERIFY(row_res.isOk());
        QCOMPARE(row_res.value().state->mapSize(), QSize(10, 1));
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(row_res.value().state->map()[static_cast<size_t>(i)], static_cast<uint16_t>(i));
        }
    }

    // .vchar64proj v6 save/reload round-trip for the 32x32 Bitmap Hi-Res specimen State.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString proj_path = QDir(temp_dir.path()).filePath(QStringLiteral("huge_font_32x32.vchar64proj"));

        const vchar64::Result<qint64> save_res = StateExport::saveVChar64(spec_state, proj_path);
        QVERIFY2(save_res.isOk(), qPrintable(save_res.errorMessage()));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, proj_path);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.errorMessage()));

        QCOMPARE(reloaded.characterMode(), spec_state.characterMode());
        QCOMPARE(reloaded.tileProperties(), spec_state.tileProperties());
        QCOMPARE(reloaded.charset(), spec_state.charset());
        QCOMPARE(reloaded.tileTable(), spec_state.tileTable());
        QCOMPARE(reloaded.tileColors(), spec_state.tileColors());
        QCOMPARE(reloaded.tileScreenColors(), spec_state.tileScreenColors());
        QCOMPARE(reloaded.mapSize(), spec_state.mapSize());
        QCOMPARE(reloaded.map(), spec_state.map());
        QCOMPARE(reloaded.screenColorMaps(), spec_state.screenColorMaps());
        QCOMPARE(reloaded.exportProperties(), spec_state.exportProperties());
        QCOMPARE(reloaded.fontKerning(), spec_state.fontKerning());
    }
}

void TestFontImporter::testErrorHandlingAndInputValidation()
{
    const auto make_valid_set = [](bool is_mc = false) {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 2;
        set.tileHeightChars = 2;
        set.cellPixelWidth = is_mc ? 4 : 8;
        set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'A', 2, 2, set.cellPixelWidth));
        return set;
    };

    // 1. Extended Color Mode rejected with UnsupportedFormat.
    {
        const vchar64::RasterizedFontSet set = make_valid_set();
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::UnsupportedFormat);
    }

    // 2. Empty glyphs rejected with InvalidDimensions.
    {
        vchar64::RasterizedFontSet set = make_valid_set();
        set.glyphs.clear();
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, { });
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 3. Invalid tileWidthChars / tileHeightChars in {0, -1, 33}.
    for (const int bad_dim : { 0, -1, 33 }) {
        vchar64::RasterizedFontSet bad_w = make_valid_set();
        bad_w.tileWidthChars = bad_dim;
        const vchar64::Result<vchar64::FontImportOutput> res_w = vchar64::convertRasterizedFontToState(bad_w, { });
        QVERIFY(!res_w.isOk());
        QCOMPARE(res_w.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_h = make_valid_set();
        bad_h.tileHeightChars = bad_dim;
        const vchar64::Result<vchar64::FontImportOutput> res_h = vchar64::convertRasterizedFontToState(bad_h, { });
        QVERIFY(!res_h.isOk());
        QCOMPARE(res_h.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 4. Glyph count exceeding mode tile ceiling: 1025 in Text Hi-Res, 4097 in Bitmap Hi-Res.
    {
        vchar64::RasterizedFontSet text_over;
        text_over.tileWidthChars = 1;
        text_over.tileHeightChars = 1;
        text_over.cellPixelWidth = 8;
        const vchar64::RasterizedGlyphBitmap one_glyph = MakeSyntheticRasterizedGlyph(U'A', 1, 1, 8);
        text_over.glyphs.assign(1025U, one_glyph);
        vchar64::FontImportOptions text_opts;
        text_opts.characterMode = State::CHARACTER_MODE_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> res_text = vchar64::convertRasterizedFontToState(text_over, text_opts);
        QVERIFY(!res_text.isOk());
        QCOMPARE(res_text.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bm_over = text_over;
        bm_over.glyphs.assign(4097U, one_glyph);
        vchar64::FontImportOptions bm_opts;
        bm_opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> res_bm = vchar64::convertRasterizedFontToState(bm_over, bm_opts);
        QVERIFY(!res_bm.isOk());
        QCOMPARE(res_bm.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 5. Wrong cellPixelWidth (4 in Hi-Res, 8 in Multicolor, 0, 16).
    for (const int bad_px_w : { 4, 0, 16 }) {
        vchar64::RasterizedFontSet set = make_valid_set(false);
        set.cellPixelWidth = bad_px_w;
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
    for (const int bad_px_w : { 8, 0, 16 }) {
        vchar64::RasterizedFontSet set = make_valid_set(true);
        set.cellPixelWidth = bad_px_w;
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 6. Null QImage, wrong QImage::Format, and off-by-1 bitmap dimensions.
    {
        vchar64::RasterizedFontSet null_img = make_valid_set();
        null_img.glyphs[0].coverage = QImage();
        const vchar64::Result<vchar64::FontImportOutput> res_null = vchar64::convertRasterizedFontToState(null_img, { });
        QVERIFY(!res_null.isOk());
        QCOMPARE(res_null.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet wrong_fmt = make_valid_set();
        wrong_fmt.glyphs[0].coverage = QImage(16, 16, QImage::Format_ARGB32);
        const vchar64::Result<vchar64::FontImportOutput> res_fmt = vchar64::convertRasterizedFontToState(wrong_fmt, { });
        QVERIFY(!res_fmt.isOk());
        QCOMPARE(res_fmt.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_w_px = make_valid_set();
        bad_w_px.glyphs[0].coverage = QImage(15, 16, QImage::Format_Grayscale8);
        const vchar64::Result<vchar64::FontImportOutput> res_w_px = vchar64::convertRasterizedFontToState(bad_w_px, { });
        QVERIFY(!res_w_px.isOk());
        QCOMPARE(res_w_px.error().code, vchar64::ErrorCode::InvalidDimensions);

        vchar64::RasterizedFontSet bad_h_px = make_valid_set();
        bad_h_px.glyphs[0].coverage = QImage(16, 17, QImage::Format_Grayscale8);
        const vchar64::Result<vchar64::FontImportOutput> res_h_px = vchar64::convertRasterizedFontToState(bad_h_px, { });
        QVERIFY(!res_h_px.isOk());
        QCOMPARE(res_h_px.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 7. Valid edge cases: all-blank glyphs & non-BMP char32_t code point.
    {
        vchar64::RasterizedFontSet blank_set;
        blank_set.tileWidthChars = 2;
        blank_set.tileHeightChars = 2;
        blank_set.cellPixelWidth = 8;
        blank_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U' ', 2, 2, 8));
        blank_set.glyphs.push_back(MakeSyntheticRasterizedGlyph(U'\U0001F600', 2, 2, 8));

        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(blank_set, { });
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(res.value().stats.finalCharCount, 1);
        QCOMPARE(res.value().stats.uniqueCharsBeforeMerge, 1);
        QCOMPARE(res.value().state->maxTiles(), 2);
        for (const uint16_t entry : res.value().state->tileTable()) {
            QCOMPARE(entry, uint16_t { 0U });
        }
    }
}

void TestFontImporter::testOpticalAndTrueTypeKerningAssembly()
{
    // 1. Optical auto-kerning (`kOptical`) on 4x4 (32x32 px) Hi-Res synthetic " AVITo".
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 4;
        set.tileHeightChars = 4;
        set.cellPixelWidth = 8;
        set.autoTileWidthChars = 4;
        set.resolvedPixelSize = 28;

        // Tile 0: ' ' (blank)
        vchar64::RasterizedGlyphBitmap g_space = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 8);

        // Tile 1: 'A' (diagonal A spanning x = 3..28, y = 2..29 -> ink 26, leftMargin 3)
        vchar64::RasterizedGlyphBitmap g_a = MakeSyntheticRasterizedGlyph(U'A', 4, 4, 8);
        for (int y = 2; y <= 29; ++y) {
            const int inset = ((29 - y) * 10) / 27;
            FillCoverageRect(g_a.coverage, 3 + inset, y, 28 - inset, y);
        }

        // Tile 2: 'V' (inverted diagonal V spanning x = 3..28, y = 2..29 -> ink 26, leftMargin 3)
        vchar64::RasterizedGlyphBitmap g_v = MakeSyntheticRasterizedGlyph(U'V', 4, 4, 8);
        for (int y = 2; y <= 29; ++y) {
            const int inset = ((y - 2) * 10) / 27;
            FillCoverageRect(g_v.coverage, 3 + inset, y, 28 - inset, y);
        }

        // Tile 3: 'I' (narrow vertical bar x = 13..18, y = 2..29 -> ink 6, leftMargin 13)
        vchar64::RasterizedGlyphBitmap g_i = MakeSyntheticRasterizedGlyph(U'I', 4, 4, 8);
        FillCoverageRect(g_i.coverage, 13, 2, 18, 29);

        // Tile 4: 'T' (crossbar x = 2..29 y = 2..6 + stem x = 13..18 y = 7..29 -> ink 28, leftMargin 2)
        vchar64::RasterizedGlyphBitmap g_t = MakeSyntheticRasterizedGlyph(U'T', 4, 4, 8);
        FillCoverageRect(g_t.coverage, 2, 2, 29, 6);
        FillCoverageRect(g_t.coverage, 13, 7, 18, 29);

        // Tile 5: 'o' (lowercase body x = 7..24, y = 14..29 -> ink 18, leftMargin 7)
        vchar64::RasterizedGlyphBitmap g_o = MakeSyntheticRasterizedGlyph(U'o', 4, 4, 8);
        FillCoverageRect(g_o.coverage, 7, 14, 24, 29);

        set.glyphs.push_back(std::move(g_space));
        set.glyphs.push_back(std::move(g_a));
        set.glyphs.push_back(std::move(g_v));
        set.glyphs.push_back(std::move(g_i));
        set.glyphs.push_back(std::move(g_t));
        set.glyphs.push_back(std::move(g_o));

        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;
        opts.paddingPx = 2;

        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

        const State& state = *res.value().state;
        const vchar64::FontImportStats& stats = res.value().stats;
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
        vchar64::FontImportOptions flush_opts = opts;
        flush_opts.paddingPx = 0;
        const vchar64::Result<vchar64::FontImportOutput> flush_res = vchar64::convertRasterizedFontToState(set, flush_opts);
        QVERIFY2(flush_res.isOk(), qPrintable(flush_res.errorMessage()));
        const vchar64::FontKerningTable& flush_tbl = flush_res.value().state->fontKerning();
        QCOMPARE(flush_tbl.defaultTrackingPx, uint8_t { 0U });
        QCOMPARE(flush_tbl.glyphs[1].advanceWidth, uint16_t { 26U });
        QCOMPARE(flush_tbl.glyphs[3].advanceWidth, uint16_t { 6U });
    }

    // 2. Text Multicolor ordering guard: computeOpticalFontKerning() MUST run AFTER pen_fg = (fg & 7) | 8!
    {
        vchar64::RasterizedFontSet mc_set;
        mc_set.tileWidthChars = 4;
        mc_set.tileHeightChars = 4;
        mc_set.cellPixelWidth = 4; // 16 multicolor pixels wide (32 display px)
        mc_set.autoTileWidthChars = 4;
        mc_set.resolvedPixelSize = 28;

        // Tile 0: 'T' in MC coords (mx 1..14 -> display x 2..29, ink = 28 display px; stem mx 6..9).
        vchar64::RasterizedGlyphBitmap g_t = MakeSyntheticRasterizedGlyph(U'T', 4, 4, 4);
        FillCoverageRect(g_t.coverage, 1, 2, 14, 6, 240U);
        FillCoverageRect(g_t.coverage, 6, 7, 9, 29, 240U);

        // Tile 1: 'o' in MC coords (mx 3..11 -> display x 6..23, y 14..29 -> tucks under 'T').
        vchar64::RasterizedGlyphBitmap g_o = MakeSyntheticRasterizedGlyph(U'o', 4, 4, 4);
        FillCoverageRect(g_o.coverage, 3, 14, 11, 29, 240U);

        mc_set.glyphs.push_back(std::move(g_t));
        mc_set.glyphs.push_back(std::move(g_o));

        vchar64::FontImportOptions mc_opts;
        mc_opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        mc_opts.foregroundColor = 1U; // < 8; Stage 2 upgrades to (1 & 7) | 8 = 9.
        mc_opts.paddingPx = 1; // Odd tracking -> snaps up to even (2) ONLY if MC pen bit 3 is committed first!
        mc_opts.kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;

        const vchar64::Result<vchar64::FontImportOutput> mc_res = vchar64::convertRasterizedFontToState(mc_set, mc_opts);
        QVERIFY2(mc_res.isOk(), qPrintable(mc_res.errorMessage()));

        const State& mc_state = *mc_res.value().state;
        QVERIFY(mc_state.shouldBeDisplayedInMulticolor2(0));
        QVERIFY(mc_state.shouldBeDisplayedInMulticolor2(1));
        const vchar64::FontKerningTable& mc_kern = mc_state.fontKerning();
        // 'T' ink is 28 px; odd tracking 1 snaps to 2 in MC -> advanceWidth == 30 (NOT 29).
        QCOMPARE(mc_kern.glyphs[0].advanceWidth, uint16_t { 30U });
        const int16_t to_delta = mc_kern.pairDelta(0U, 1U);
        QVERIFY(to_delta < 0);
        QCOMPARE(static_cast<int>(to_delta) % 2, 0);
    }

    // 3. TrueType Native (`kTrueType`): monospaced "AIA" alignment invariance across kLeft, kCenter, kRight.
    {
        struct AlignmentFixture {
            vchar64::FontHorizontalAlignment alignment;
            std::array<int, 3> ink_min_x;
        };
        const std::array<AlignmentFixture, 3> fixtures = { {
            { vchar64::FontHorizontalAlignment::kLeft, { 0, 0, 0 } },
            { vchar64::FontHorizontalAlignment::kCenter, { 3, 13, 3 } },
            { vchar64::FontHorizontalAlignment::kRight, { 6, 26, 6 } },
        } };
        const std::array<int, 3> ink_widths = { 16, 6, 16 };
        const std::array<int, 3> native_lsb = { 2, 7, 2 };
        const std::array<int, 3> native_adv = { 20, 20, 20 };
        const std::array<char32_t, 3> cps = { U'A', U'I', U'A' };

        for (const AlignmentFixture& fx : fixtures) {
            vchar64::RasterizedFontSet set;
            set.tileWidthChars = 4;
            set.tileHeightChars = 4;
            set.cellPixelWidth = 8;
            set.nativeLeftBearingsPx.assign(native_lsb.begin(), native_lsb.end());
            set.nativeAdvancesPx.assign(native_adv.begin(), native_adv.end());

            for (size_t i = 0U; i < 3U; ++i) {
                vchar64::RasterizedGlyphBitmap g = MakeSyntheticRasterizedGlyph(cps[i], 4, 4, 8);
                FillCoverageRect(g.coverage, fx.ink_min_x[i], 4, fx.ink_min_x[i] + ink_widths[i] - 1, 27);
                set.glyphs.push_back(std::move(g));
            }

            vchar64::FontImportOptions opts;
            opts.characterMode = State::CHARACTER_MODE_HIRES;
            opts.alignment = fx.alignment;
            opts.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

            const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
            QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

            const vchar64::FontKerningTable& tbl = res.value().state->fontKerning();
            QCOMPARE(tbl.glyphs.size(), size_t { 3U });
            int cursor_x = 0;
            for (size_t i = 0U; i < 3U; ++i) {
                const int expected_lm = fx.ink_min_x[i] - native_lsb[i];
                QCOMPARE(tbl.glyphs[i].leftMargin, static_cast<int16_t>(expected_lm));
                QCOMPARE(tbl.glyphs[i].advanceWidth, uint16_t { 20U });
                // Rendered ink position `(cursor_x - leftMargin) + inkMinX` == `cursor_x + nativeLeftBearing`.
                const int rendered_ink_x = (cursor_x - static_cast<int>(tbl.glyphs[i].leftMargin)) + fx.ink_min_x[i];
                QCOMPARE(rendered_ink_x, cursor_x + native_lsb[i]);
                cursor_x += static_cast<int>(tbl.glyphs[i].advanceWidth);
            }
            if (fx.alignment == vchar64::FontHorizontalAlignment::kLeft) {
                // Explicitly confirm negative signed leftMargins under kLeft!
                QCOMPARE(tbl.glyphs[0].leftMargin, int16_t { -2 });
                QCOMPARE(tbl.glyphs[1].leftMargin, int16_t { -7 });
            }
        }
    }

    // 4. TrueType Native (`kTrueType`): italic negative-lsb 'f' touching x==0 + blank Space via pinned slot 0 + native pairs + truncation flag.
    {
        vchar64::RasterizedFontSet set;
        set.tileWidthChars = 4;
        set.tileHeightChars = 4;
        set.cellPixelWidth = 8;

        // Tile 0: Blank Space (all pixels 0 -> all tileTable entries == 0U).
        vchar64::RasterizedGlyphBitmap g_space = MakeSyntheticRasterizedGlyph(U' ', 4, 4, 8);
        // Tile 1: Italic 'f' touching left edge x == 0 (optical_ink_min_x == 0, non-blank tileTable != 0U).
        vchar64::RasterizedGlyphBitmap g_italic_f = MakeSyntheticRasterizedGlyph(U'f', 4, 4, 8);
        FillCoverageRect(g_italic_f.coverage, 0, 2, 10, 29);

        set.glyphs.push_back(std::move(g_space));
        set.glyphs.push_back(std::move(g_italic_f));
        set.nativeLeftBearingsPx = { -4, -3 };
        set.nativeAdvancesPx = { 10, 12 };
        // Unsorted pairs including valid positive/negative, a 0-delta pair, and an out-of-range pair.
        set.nativeKerningPairs = {
            vchar64::KerningPair { 1U, 0U, 2 },
            vchar64::KerningPair { 0U, 0U, 0 },
            vchar64::KerningPair { 0U, 99U, -5 },
            vchar64::KerningPair { 0U, 1U, -4 },
        };
        set.nativePairSearchTruncated = true;

        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        opts.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

        const vchar64::Result<vchar64::FontImportOutput> res = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

        const State& state = *res.value().state;
        const vchar64::FontImportStats& stats = res.value().stats;
        const vchar64::FontKerningTable& tbl = state.fontKerning();

        // Blank Space (Tile 0): leftMargin == 0 (ignoring native lsb -4), advanceWidth == 10.
        QCOMPARE(tbl.glyphs[0].leftMargin, int16_t { 0 });
        QCOMPARE(tbl.glyphs[0].advanceWidth, uint16_t { 10U });

        // Italic 'f' (Tile 1, ink at x == 0): NOT misclassified as blank -> leftMargin == 0 - (-3) == +3, advance == 12!
        QCOMPARE(tbl.glyphs[1].leftMargin, int16_t { 3 });
        QCOMPARE(tbl.glyphs[1].advanceWidth, uint16_t { 12U });

        // Native pairs normalized, sorted canonically, invalid/zero-delta dropped, truncation propagated.
        QCOMPARE(tbl.pairs.size(), size_t { 2U });
        QCOMPARE(tbl.pairs[0], (vchar64::KerningPair { 0U, 1U, -4 }));
        QCOMPARE(tbl.pairs[1], (vchar64::KerningPair { 1U, 0U, 2 }));
        QCOMPARE(stats.kerningGlyphCount, 2);
        QCOMPARE(stats.kerningPairCount, 2);
        QVERIFY(stats.kerningPairSearchTruncated);

        // Bitmap default ExportProperties includes EXPORT_FEATURE_KERNING and addresses[5] == 0x5000.
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_KERNING) != 0U);
        QCOMPARE(state.exportProperties().addresses[5], uint16_t { 0x5000U });
    }
}

QTEST_GUILESS_MAIN(TestFontImporter)
#include "tst_fontimporter.moc"
