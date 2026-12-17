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
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QCoreApplication>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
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

    const QStringList families = QFontDatabase::families();
    QVERIFY2(!families.isEmpty(), "No fonts available in QFontDatabase (check QT_QPA_FONTDIR)");
    if (!families.contains(_testFont.family(), Qt::CaseInsensitive)) {
        // Windows offscreen QBasicFontDatabase maps only scanned TTF family names,
        // not logical Win32 aliases like "MS Shell Dlg 2".
        QString selected_family;
        for (const QString& candidate : {
                 QStringLiteral("Arial"),
                 QStringLiteral("Segoe UI"),
                 QStringLiteral("Liberation Sans"),
                 QStringLiteral("DejaVu Sans"),
                 QStringLiteral("Helvetica") }) {
            if (families.contains(candidate, Qt::CaseInsensitive)) {
                selected_family = candidate;
                break;
            }
        }
        _testFont = QFont(selected_family.isEmpty() ? families.first() : selected_family);
    }
}

void TestFontImporterRaster::testRejectionsAndValidation()
{
    vchar64::FontImportOptions ecm_options;
    ecm_options.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
    ecm_options.characters = QStringLiteral(" ABC");
    const vchar64::Result<vchar64::RasterizedFontSet> ecm_result = vchar64::rasterizeFontGlyphs(_testFont, ecm_options);
    QVERIFY(!ecm_result.isOk());
    QCOMPARE(ecm_result.error().code, vchar64::ErrorCode::UnsupportedFormat);

    vchar64::FontImportOptions empty_options;
    empty_options.characterMode = State::CHARACTER_MODE_HIRES;
    empty_options.characters = QString();
    const vchar64::Result<vchar64::RasterizedFontSet> empty_result = vchar64::rasterizeFontGlyphs(_testFont, empty_options);
    QVERIFY(!empty_result.isOk());
    QCOMPARE(empty_result.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestFontImporterRaster::testHiResAndMulticolorRasterizationAndPipeline()
{
    // 1. Hi-Res 1bpp Stage 1 -> Stage 2 round-trip.
    {
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.characters = QStringLiteral(" AV");
        options.tileHeightChars = 3;
        options.autoTileWidth = true;

        const vchar64::Result<vchar64::RasterizedFontSet> raster_result = vchar64::rasterizeFontGlyphs(_testFont, options);
        QVERIFY2(raster_result.isOk(), qPrintable(raster_result.isOk() ? QString() : raster_result.errorMessage()));
        const vchar64::RasterizedFontSet& font_set = raster_result.value();
        QCOMPARE(font_set.cellPixelWidth, 8);
        QCOMPARE(font_set.tileHeightChars, 3);
        QVERIFY(font_set.tileWidthChars >= 1);
        QCOMPARE(font_set.glyphs.size(), size_t { 3U });

        for (const vchar64::RasterizedGlyphBitmap& glyph : font_set.glyphs) {
            QCOMPARE(glyph.coverage.format(), QImage::Format_Grayscale8);
            QCOMPARE(glyph.coverage.width(), font_set.tileWidthChars * 8);
            QCOMPARE(glyph.coverage.height(), 24);
        }

        // Space has no ink; 'A' and 'V' both render visible ink.
        QCOMPARE(HorizontalInkBounds(font_set.glyphs[0].coverage).second, -1);
        QVERIFY(HorizontalInkBounds(font_set.glyphs[1].coverage).second >= 0);
        QVERIFY(HorizontalInkBounds(font_set.glyphs[2].coverage).second >= 0);

        const vchar64::Result<vchar64::FontImportOutput> convert_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.isOk() ? QString() : convert_result.errorMessage()));
        QVERIFY(convert_result.value().state != nullptr);
        QVERIFY(convert_result.value().state->getLoadedFilename().isEmpty());
        QVERIFY(convert_result.value().state->getSavedFilename().isEmpty());
        QCOMPARE(convert_result.value().state->maxTiles(), 3);
    }

    // 2. Multicolor 2:1 Stage 1 -> Stage 2 round-trip.
    {
        vchar64::FontImportOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.characters = QStringLiteral(" AV");
        options.tileHeightChars = 3;
        options.autoTileWidth = true;

        const vchar64::Result<vchar64::RasterizedFontSet> raster_result = vchar64::rasterizeFontGlyphs(_testFont, options);
        QVERIFY2(raster_result.isOk(), qPrintable(raster_result.isOk() ? QString() : raster_result.errorMessage()));
        const vchar64::RasterizedFontSet& font_set = raster_result.value();
        QCOMPARE(font_set.cellPixelWidth, 4);
        QCOMPARE(font_set.glyphs.size(), size_t { 3U });
        QCOMPARE(font_set.glyphs[1].coverage.width(), font_set.tileWidthChars * 4);
        QCOMPARE(font_set.glyphs[1].coverage.height(), 24);
        QVERIFY(HorizontalInkBounds(font_set.glyphs[1].coverage).second >= 0);

        const vchar64::Result<vchar64::FontImportOutput> convert_result = vchar64::convertRasterizedFontToState(font_set, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.isOk() ? QString() : convert_result.errorMessage()));
        QVERIFY(convert_result.value().state != nullptr);
        QCOMPARE(convert_result.value().state->characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    }
}

void TestFontImporterRaster::testHorizontalAlignmentLeftCenterRight()
{
    vchar64::FontImportOptions options;
    options.characterMode = State::CHARACTER_MODE_HIRES;
    options.characters = QStringLiteral("I");
    options.tileHeightChars = 2;
    options.autoTileWidth = false;
    options.manualTileWidthChars = 4; // 32px wide canvas so 'I' has clear horizontal slack.
    options.paddingPx = 1;

    options.alignment = vchar64::FontHorizontalAlignment::kLeft;
    const vchar64::Result<vchar64::RasterizedFontSet> left_result = vchar64::rasterizeFontGlyphs(_testFont, options);
    QVERIFY(left_result.isOk());

    options.alignment = vchar64::FontHorizontalAlignment::kCenter;
    const vchar64::Result<vchar64::RasterizedFontSet> center_result = vchar64::rasterizeFontGlyphs(_testFont, options);
    QVERIFY(center_result.isOk());

    options.alignment = vchar64::FontHorizontalAlignment::kRight;
    const vchar64::Result<vchar64::RasterizedFontSet> right_result = vchar64::rasterizeFontGlyphs(_testFont, options);
    QVERIFY(right_result.isOk());

    const auto [left_min_x, left_max_x] = HorizontalInkBounds(left_result.value().glyphs[0].coverage);
    const auto [center_min_x, center_max_x] = HorizontalInkBounds(center_result.value().glyphs[0].coverage);
    const auto [right_min_x, right_max_x] = HorizontalInkBounds(right_result.value().glyphs[0].coverage);
    QVERIFY(left_max_x >= left_min_x && center_max_x >= center_min_x && right_max_x >= right_min_x);
    QVERIFY(left_min_x < center_min_x);
    QVERIFY(center_min_x < right_min_x);
}

void TestFontImporterRaster::testScaleClippingDetection()
{
    vchar64::FontImportOptions options;
    options.characterMode = State::CHARACTER_MODE_HIRES;
    options.characters = QStringLiteral("W");
    options.tileHeightChars = 3; // 24px tall -> 'W' is much wider than 8px!
    options.autoTileWidth = false;
    options.manualTileWidthChars = 1; // 8px wide box forces horizontal clipping.
    options.fontScalePercent = 120;
    options.paddingPx = 0;

    const vchar64::Result<vchar64::RasterizedFontSet> raster_result = vchar64::rasterizeFontGlyphs(_testFont, options);
    QVERIFY2(raster_result.isOk(), qPrintable(raster_result.isOk() ? QString() : raster_result.errorMessage()));
    QCOMPARE(raster_result.value().clippedGlyphCount, 1);
    QVERIFY(raster_result.value().glyphs[0].clipped);
}

void TestFontImporterRaster::testTrueTypeNativeKerningExtraction()
{
    vchar64::FontImportOptions options;
    options.characterMode = State::CHARACTER_MODE_HIRES;
    options.characters = QStringLiteral(" AVTo");
    options.tileHeightChars = 3;
    options.autoTileWidth = true;
    options.kerningAlgorithm = vchar64::FontKerningAlgorithm::kTrueType;

    const vchar64::Result<vchar64::RasterizedFontSet> raster_result = vchar64::rasterizeFontGlyphs(_testFont, options);
    QVERIFY2(raster_result.isOk(), qPrintable(raster_result.isOk() ? QString() : raster_result.errorMessage()));
    const vchar64::RasterizedFontSet& font_set = raster_result.value();
    QCOMPARE(font_set.nativeLeftBearingsPx.size(), size_t { 5U });
    QCOMPARE(font_set.nativeAdvancesPx.size(), size_t { 5U });
    QCOMPARE(font_set.nativeLeftBearingsPx[0], 0);
    QVERIFY(font_set.nativeAdvancesPx[0] > 0);
    for (size_t i = 1U; i < font_set.nativeAdvancesPx.size(); ++i) {
        QVERIFY(font_set.nativeAdvancesPx[i] > 0);
    }

    // Native kerning pairs must be strictly sorted by (leftTile, rightTile) and non-zero.
    for (size_t i = 0U; i < font_set.nativeKerningPairs.size(); ++i) {
        QVERIFY(font_set.nativeKerningPairs[i].deltaPx != 0);
        if (i > 0U) {
            const vchar64::KerningPair& previous_pair = font_set.nativeKerningPairs[i - 1U];
            const vchar64::KerningPair& current_pair = font_set.nativeKerningPairs[i];
            QVERIFY(previous_pair.leftTile < current_pair.leftTile
                || (previous_pair.leftTile == current_pair.leftTile
                    && previous_pair.rightTile < current_pair.rightTile));
        }
    }

    const vchar64::Result<vchar64::FontImportOutput> convert_result = vchar64::convertRasterizedFontToState(font_set, options);
    QVERIFY2(convert_result.isOk(), qPrintable(convert_result.isOk() ? QString() : convert_result.errorMessage()));
    QVERIFY(convert_result.value().state != nullptr);
    QVERIFY(convert_result.value().state->fontKerning().enabled);
    QCOMPARE(convert_result.value().state->fontKerning().glyphs.size(), size_t { 5U });
    QCOMPARE(convert_result.value().stats.kerningGlyphCount, 5);
}

QTEST_MAIN(TestFontImporterRaster)
#include "tst_fontimporter_raster.moc"
