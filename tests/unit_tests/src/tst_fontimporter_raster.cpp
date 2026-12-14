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

// Offscreen QGuiApplication test suite exercising Stage 1 of FontImporter
// (`rasterizeFontGlyphs` and native TrueType kerning extraction) without any
// Qt6::Widgets dependency.

#include <algorithm>
#include <cstdint>
#include <utility>

#include <QCoreApplication>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QString>
#include <QtTest>

#include "core/fontimporter.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "state.h"

namespace {

// Returns `(min_x, max_x)` of non-zero pixels in `coverage`, or `(-1, -1)` if blank.
[[nodiscard]] std::pair<int, int> HorizontalInkBounds(const QImage& coverage)
{
    int min_x = coverage.width();
    int max_x = -1;
    for (int y = 0; y < coverage.height(); ++y) {
        const uint8_t* const row = coverage.constScanLine(y);
        for (int x = 0; x < coverage.width(); ++x) {
            if (row[x] > 0U) {
                min_x = std::min(min_x, x);
                max_x = std::max(max_x, x);
            }
        }
    }
    if (max_x < min_x) {
        return { -1, -1 };
    }
    return { min_x, max_x };
}

} // namespace

class TestFontImporterRaster : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void testRejectionsAndValidation();
    void testHiResAndMulticolorRasterizationAndPipeline();
    void testHorizontalAlignmentLeftCenterRight();
    void testScaleClippingDetection();
    void testTrueTypeNativeKerningExtraction();

private:
    QFont _testFont;
};

void TestFontImporterRaster::initTestCase()
{
    QVERIFY(qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr);
    _testFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
}

void TestFontImporterRaster::testRejectionsAndValidation()
{
    vchar64::FontImportOptions ecm_opts;
    ecm_opts.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
    ecm_opts.characters = QStringLiteral(" ABC");
    const vchar64::Result<vchar64::RasterizedFontSet> ecm_res = vchar64::rasterizeFontGlyphs(_testFont, ecm_opts);
    QVERIFY(!ecm_res.isOk());
    QCOMPARE(ecm_res.error().code, vchar64::ErrorCode::UnsupportedFormat);

    vchar64::FontImportOptions empty_opts;
    empty_opts.characterMode = State::CHARACTER_MODE_HIRES;
    empty_opts.characters = QString();
    const vchar64::Result<vchar64::RasterizedFontSet> empty_res = vchar64::rasterizeFontGlyphs(_testFont, empty_opts);
    QVERIFY(!empty_res.isOk());
    QCOMPARE(empty_res.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestFontImporterRaster::testHiResAndMulticolorRasterizationAndPipeline()
{
    // 1. Hi-Res 1bpp Stage 1 -> Stage 2 round-trip.
    {
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.characters = QStringLiteral(" AV");
        opts.tileHeightChars = 3;
        opts.autoTileWidth = true;

        const vchar64::Result<vchar64::RasterizedFontSet> raster = vchar64::rasterizeFontGlyphs(_testFont, opts);
        QVERIFY2(raster.isOk(), qPrintable(raster.isOk() ? QString() : raster.errorMessage()));
        const vchar64::RasterizedFontSet& set = raster.value();
        QCOMPARE(set.cellPixelWidth, 8);
        QCOMPARE(set.tileHeightChars, 3);
        QVERIFY(set.tileWidthChars >= 1);
        QCOMPARE(set.glyphs.size(), size_t { 3U });

        for (const vchar64::RasterizedGlyphBitmap& glyph : set.glyphs) {
            QCOMPARE(glyph.coverage.format(), QImage::Format_Grayscale8);
            QCOMPARE(glyph.coverage.width(), set.tileWidthChars * 8);
            QCOMPARE(glyph.coverage.height(), 24);
        }

        // Space has no ink; 'A' and 'V' both render visible ink.
        QCOMPARE(HorizontalInkBounds(set.glyphs[0].coverage).second, -1);
        QVERIFY(HorizontalInkBounds(set.glyphs[1].coverage).second >= 0);
        QVERIFY(HorizontalInkBounds(set.glyphs[2].coverage).second >= 0);

        const vchar64::Result<vchar64::FontImportOutput> output = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(output.isOk(), qPrintable(output.isOk() ? QString() : output.errorMessage()));
        QVERIFY(output.value().state != nullptr);
        QVERIFY(output.value().state->getLoadedFilename().isEmpty());
        QVERIFY(output.value().state->getSavedFilename().isEmpty());
        QCOMPARE(output.value().state->maxTiles(), 3);
    }

    // 2. Multicolor 2:1 Stage 1 -> Stage 2 round-trip.
    {
        vchar64::FontImportOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.characters = QStringLiteral(" AV");
        opts.tileHeightChars = 3;
        opts.autoTileWidth = true;

        const vchar64::Result<vchar64::RasterizedFontSet> raster = vchar64::rasterizeFontGlyphs(_testFont, opts);
        QVERIFY2(raster.isOk(), qPrintable(raster.isOk() ? QString() : raster.errorMessage()));
        const vchar64::RasterizedFontSet& set = raster.value();
        QCOMPARE(set.cellPixelWidth, 4);
        QCOMPARE(set.glyphs.size(), size_t { 3U });
        QCOMPARE(set.glyphs[1].coverage.width(), set.tileWidthChars * 4);
        QCOMPARE(set.glyphs[1].coverage.height(), 24);
        QVERIFY(HorizontalInkBounds(set.glyphs[1].coverage).second >= 0);

        const vchar64::Result<vchar64::FontImportOutput> output = vchar64::convertRasterizedFontToState(set, opts);
        QVERIFY2(output.isOk(), qPrintable(output.isOk() ? QString() : output.errorMessage()));
        QVERIFY(output.value().state != nullptr);
        QCOMPARE(output.value().state->characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    }
}

void TestFontImporterRaster::testHorizontalAlignmentLeftCenterRight()
{
    vchar64::FontImportOptions opts;
    opts.characterMode = State::CHARACTER_MODE_HIRES;
    opts.characters = QStringLiteral("I");
    opts.tileHeightChars = 2;
    opts.autoTileWidth = false;
    opts.manualTileWidthChars = 4; // 32px wide canvas so 'I' has clear horizontal slack.
    opts.paddingPx = 1;

    opts.alignment = vchar64::FontHorizontalAlignment::kLeft;
    const auto left_res = vchar64::rasterizeFontGlyphs(_testFont, opts);
    QVERIFY(left_res.isOk());

    opts.alignment = vchar64::FontHorizontalAlignment::kCenter;
    const auto center_res = vchar64::rasterizeFontGlyphs(_testFont, opts);
    QVERIFY(center_res.isOk());

    opts.alignment = vchar64::FontHorizontalAlignment::kRight;
    const auto right_res = vchar64::rasterizeFontGlyphs(_testFont, opts);
    QVERIFY(right_res.isOk());

    const auto [left_min, left_max] = HorizontalInkBounds(left_res.value().glyphs[0].coverage);
    const auto [center_min, center_max] = HorizontalInkBounds(center_res.value().glyphs[0].coverage);
    const auto [right_min, right_max] = HorizontalInkBounds(right_res.value().glyphs[0].coverage);
    QVERIFY(left_max >= left_min && center_max >= center_min && right_max >= right_min);
    QVERIFY(left_min < center_min);
    QVERIFY(center_min < right_min);
}

void TestFontImporterRaster::testScaleClippingDetection()
{
    vchar64::FontImportOptions opts;
    opts.characterMode = State::CHARACTER_MODE_HIRES;
    opts.characters = QStringLiteral("W");
    opts.tileHeightChars = 3; // 24px tall -> 'W' is much wider than 8px!
    opts.autoTileWidth = false;
    opts.manualTileWidthChars = 1; // 8px wide box forces horizontal clipping.
    opts.fontScalePercent = 120;
    opts.paddingPx = 0;

    const auto res = vchar64::rasterizeFontGlyphs(_testFont, opts);
    QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
    QCOMPARE(res.value().clippedGlyphCount, 1);
    QVERIFY(res.value().glyphs[0].clipped);
}

void TestFontImporterRaster::testTrueTypeNativeKerningExtraction()
{
    vchar64::FontImportOptions opts;
    opts.characterMode = State::CHARACTER_MODE_HIRES;
    opts.characters = QStringLiteral(" AVTo");
    opts.tileHeightChars = 3;
    opts.autoTileWidth = true;
    opts.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

    const auto raster = vchar64::rasterizeFontGlyphs(_testFont, opts);
    QVERIFY2(raster.isOk(), qPrintable(raster.isOk() ? QString() : raster.errorMessage()));
    const vchar64::RasterizedFontSet& set = raster.value();
    QCOMPARE(set.nativeLeftBearingsPx.size(), size_t { 5U });
    QCOMPARE(set.nativeAdvancesPx.size(), size_t { 5U });
    QCOMPARE(set.nativeLeftBearingsPx[0], 0);
    QVERIFY(set.nativeAdvancesPx[0] > 0);
    for (size_t i = 1U; i < set.nativeAdvancesPx.size(); ++i) {
        QVERIFY(set.nativeAdvancesPx[i] > 0);
    }

    // Native kerning pairs must be strictly sorted by (leftTile, rightTile) and non-zero.
    for (size_t i = 0U; i < set.nativeKerningPairs.size(); ++i) {
        QVERIFY(set.nativeKerningPairs[i].deltaPx != 0);
        if (i > 0U) {
            const auto& prev = set.nativeKerningPairs[i - 1U];
            const auto& cur = set.nativeKerningPairs[i];
            QVERIFY(prev.leftTile < cur.leftTile || (prev.leftTile == cur.leftTile && prev.rightTile < cur.rightTile));
        }
    }

    const auto output = vchar64::convertRasterizedFontToState(set, opts);
    QVERIFY2(output.isOk(), qPrintable(output.isOk() ? QString() : output.errorMessage()));
    QVERIFY(output.value().state != nullptr);
    QVERIFY(output.value().state->fontKerning().enabled);
    QCOMPARE(output.value().state->fontKerning().glyphs.size(), size_t { 5U });
    QCOMPARE(output.value().stats.kerningGlyphCount, 5);
}

QTEST_MAIN(TestFontImporterRaster)
#include "tst_fontimporter_raster.moc"
