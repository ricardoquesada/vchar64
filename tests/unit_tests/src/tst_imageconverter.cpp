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

// Headless `QTest` suite verifying `vchar64::ImageConverter` (`decodeKoalaToIndexed`,
// `prepareSourcePreviewImage`, `renderIndexedPreviewImage`, `convertImageToState`,
// and `convertIndexedToState`) across VIC-II Hi-Res, Multicolor, Extended Color,
// Bitmap Hi-Res, and Bitmap Multicolor modes, `WxH` Arbitrary tiles, alpha-matte
// compositing, color adjustments, cell-aware dithering, opt-in `O(U^2)` lossy budget
// fitting, and Golden Koala `.koa` parity.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QIODevice>
#include <QImage>
#include <QImageReader>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QRgb>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include "core/documentimagerenderer.h"
#include "core/imageconverter.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"

namespace {

// Builds a synthetic 10,002- or 10,003-byte Koala Painter PRG payload in memory.
[[nodiscard]] QByteArray BuildSyntheticKoalaPayload(
    const std::array<uint8_t, 8000>& bitmap,
    const std::array<uint8_t, 1000>& screen_ram,
    const std::array<uint8_t, 1000>& color_ram,
    uint8_t background_color,
    bool include_background_byte)
{
    QByteArray payload;
    payload.reserve(include_background_byte ? 10003 : 10002);
    payload.append('\x00');
    payload.append('\x60');
    payload.append(reinterpret_cast<const char*>(bitmap.data()), static_cast<qsizetype>(bitmap.size()));
    payload.append(reinterpret_cast<const char*>(screen_ram.data()), static_cast<qsizetype>(screen_ram.size()));
    payload.append(reinterpret_cast<const char*>(color_ram.data()), static_cast<qsizetype>(color_ram.size()));
    if (include_background_byte) {
        payload.append(static_cast<char>(background_color));
    }
    return payload;
}

// Generates a deterministic grid of distinct `width_chars x height_chars` blocks for budget tests.
[[nodiscard]] QImage MakeSolidBlockPatternImage(
    int width_chars,
    int height_chars,
    int cell_pixel_width,
    int cell_pixel_height)
{
    QImage image(width_chars * cell_pixel_width, height_chars * cell_pixel_height, QImage::Format_ARGB32);
    image.fill(Palette::getColor(0).rgba());
    for (int cell_y = 0; cell_y < height_chars; ++cell_y) {
        for (int cell_x = 0; cell_x < width_chars; ++cell_x) {
            const uint32_t seed = static_cast<uint32_t>((cell_y * width_chars) + cell_x + 1);
            const QRgb foreground_rgb = Palette::getColor(1 + static_cast<int>(seed % 15U)).rgba();
            for (int local_y = 0; local_y < cell_pixel_height; ++local_y) {
                QRgb* const line = static_cast<QRgb*>(static_cast<void*>(image.scanLine((cell_y * cell_pixel_height) + local_y)));
                for (int local_x = 0; local_x < cell_pixel_width; ++local_x) {
                    bool is_foreground = false;
                    if (local_y < 2) {
                        const int bit_position = (local_y * cell_pixel_width) + local_x;
                        is_foreground = ((seed >> static_cast<unsigned int>(bit_position)) & 0x01U) != 0U;
                    } else if (local_y == 2 && local_x == 0) {
                        is_foreground = true; // Guarantee non-zero distinctness from all-zero blank glyph.
                    }
                    if (is_foreground) {
                        line[(cell_x * cell_pixel_width) + local_x] = foreground_rgb;
                    }
                }
            }
        }
    }
    return image;
}

// Verifies that two converted `State` instances share identical modes, geometry, and buffers.
void AssertBuffersMatch(const State& lhs, const State& rhs)
{
    QCOMPARE(lhs.characterMode(), rhs.characterMode());
    QCOMPARE(lhs.getForegroundColorMode(), rhs.getForegroundColorMode());
    QCOMPARE(lhs.mapSize(), rhs.mapSize());
    QCOMPARE(lhs.tileProperties(), rhs.tileProperties());
    QCOMPARE(lhs.charset(), rhs.charset());
    QCOMPARE(lhs.tileTable(), rhs.tileTable());
    QCOMPARE(lhs.map(), rhs.map());
    QCOMPARE(lhs.colorMap(), rhs.colorMap());
    QCOMPARE(lhs.tileColors(), rhs.tileColors());
}

} // namespace

class TestImageConverter : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testInvalidInputsAndBoundsRejection();
    void testMulticolorBit3AcrossAllForegroundModes();
    void testVicModesAndArbitraryWxHTiles_data();
    void testVicModesAndArbitraryWxHTiles();
    void testScaleModesAspectAndSourceFormats();
    void testCropRegionAndPreserveFullCanvas();
    void testColorAdjustmentsAndAlphaMatteNoHalo();
    void testCellAwareDitheringAndColorMetrics();
    void testEcmBankEncodingAnd64CharCap();
    void testDeduplicationAndOptInForceFitBudgets();
    void testRegisterSelectionAndManualPadding();
    void testGoldenKoalaEndToEndParity();
    void testEncodedPngBmpJpgRoundTrip();
    void testRepositoryImageFixtures();
    void testBitmapHiResConversionAllColorModesAndDithering();
    void testBitmapMulticolorConversionFull4BitCmxLoAndDoubleWide();
    void testBitmapFullScreen1000CellsForceFitAndRepoFixtures();
    void testRejectPerCharDefAndBlendOddIndexedColumns();
    void testForceFitMulticolorCrossPaletteAndPerCharTileMerge();
    void testPetsciiBundledRomsMetricsAndCrop();
    void testPetsciiBlankCellsMapToSpaceNotAtSign();
    void testComputeTargetCanvasAndIndexedDimensionOverflowGuards();
    void testPonytailAuditAlphaPreScaleNoHaloAndOriginal();
    void testWave3PetsciiPreserveFullCanvasInvertedCropAndSpeed();
    void testWave4IndexedDoubleWideAndPetsciiRejection();
    void testPetsciiSolidBackgroundCellsKeepBlankSlotAndDefaultFg();

private:
    int _savedPalette = Palette::PEPTO;
};

void TestImageConverter::initTestCase()
{
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    _savedPalette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);
}

void TestImageConverter::cleanupTestCase()
{
    Palette::setActivePalette(_savedPalette);
}

void TestImageConverter::testInvalidInputsAndBoundsRejection()
{
    vchar64::ImageConversionOptions default_options;

    const vchar64::Result<vchar64::ImageConversionOutput> null_convert = vchar64::convertImageToState(QImage(), default_options);
    QVERIFY(!null_convert.isOk());
    QCOMPARE(null_convert.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!null_convert.errorMessage().isEmpty());

    const vchar64::Result<QImage> null_preview = vchar64::prepareSourcePreviewImage(QImage(), default_options);
    QVERIFY(!null_preview.isOk());
    QCOMPARE(null_preview.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!null_preview.errorMessage().isEmpty());

    {
        vchar64::IndexedC64Image bad_indexed_image;
        bad_indexed_image.width = 0;
        bad_indexed_image.height = 10;
        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(
            bad_indexed_image,
            default_options);
        QVERIFY(!convert_result.isOk());
        QCOMPARE(convert_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        const vchar64::Result<QImage> preview_result = vchar64::renderIndexedPreviewImage(bad_indexed_image);
        QVERIFY(!preview_result.isOk());
        QCOMPARE(preview_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        bad_indexed_image.width = 8;
        bad_indexed_image.height = -1;
        bad_indexed_image.pixels.assign(8U, 0U);
        QCOMPARE(
            vchar64::convertIndexedToState(bad_indexed_image, default_options).error().code,
            vchar64::ErrorCode::InvalidDimensions);

        bad_indexed_image.height = 8;
        bad_indexed_image.pixels.clear();
        QCOMPARE(
            vchar64::convertIndexedToState(bad_indexed_image, default_options).error().code,
            vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(
            vchar64::renderIndexedPreviewImage(bad_indexed_image).error().code,
            vchar64::ErrorCode::InvalidDimensions);

        bad_indexed_image.pixels.assign(63U, 0U);
        QCOMPARE(
            vchar64::convertIndexedToState(bad_indexed_image, default_options).error().code,
            vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(
            vchar64::renderIndexedPreviewImage(bad_indexed_image).error().code,
            vchar64::ErrorCode::InvalidDimensions);
    }

    QImage tiny_image(16, 16, QImage::Format_ARGB32);
    tiny_image.fill(Qt::black);

    static constexpr std::array<QSize, 4> kBadCustomSizes = {
        QSize(0, 10),
        QSize(513, 10),
        QSize(10, 513),
        QSize(200, 200),
    };
    for (const QSize& bad_size : kBadCustomSizes) {
        vchar64::ImageConversionOptions custom_options = default_options;
        custom_options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        custom_options.customCharSize = bad_size;

        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(tiny_image, custom_options);
        QVERIFY(!preview_result.isOk());
        QCOMPARE(preview_result.error().code, vchar64::ErrorCode::InvalidDimensions);

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            tiny_image,
            custom_options);
        QVERIFY(!convert_result.isOk());
        QCOMPARE(convert_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    QImage huge_image(4104, 16, QImage::Format_ARGB32);
    huge_image.fill(Qt::black);
    vchar64::ImageConversionOptions original_options = default_options;
    original_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    original_options.characterMode = State::CHARACTER_MODE_HIRES;
    const vchar64::Result<vchar64::ImageConversionOutput> huge_result = vchar64::convertImageToState(
        huge_image,
        original_options);
    QVERIFY(!huge_result.isOk());
    QCOMPARE(huge_result.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestImageConverter::testMulticolorBit3AcrossAllForegroundModes()
{
    QImage source_image(16, 16, QImage::Format_ARGB32);
    source_image.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            if (x < 2) {
                source_image.setPixelColor(x, y, Palette::getColor(5));
            } else if (x < 4) {
                source_image.setPixelColor(x, y, Palette::getColor(7));
            } else if (x < 6) {
                source_image.setPixelColor(x, y, Palette::getColor(2)); // Red (< 8)
            }
        }
    }
    // Second tile area exercises candidate fg color >= 8 (10 = Light Red).
    for (int y = 8; y < 16; ++y) {
        for (int x = 8; x < 16; ++x) {
            source_image.setPixelColor(x, y, Palette::getColor(10));
        }
    }

    static constexpr std::array<State::ForegroundColorMode, 3> kForegroundModes = {
        State::FOREGROUND_COLOR_PER_CHAR,
        State::FOREGROUND_COLOR_PER_TILE,
        State::FOREGROUND_COLOR_GLOBAL,
    };
    static constexpr std::array<QSize, 2> kTileSizes = { QSize(1, 1), QSize(2, 2) };

    for (const State::ForegroundColorMode foreground_mode : kForegroundModes) {
        for (const QSize& tile_size : kTileSizes) {
            vchar64::ImageConversionOptions options;
            options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            options.foregroundColorMode = foreground_mode;
            options.tileSize = tile_size;
            options.scaleMode = vchar64::ImageScaleMode::kOriginal;
            options.registerMode = vchar64::RegisterSelectionMode::kManual;
            options.manualBgColors = { 0U, 5U, 7U, 15U };
            options.manualGlobalForeground = 2U;

            const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
                source_image,
                options);
            QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
            const State& state = *convert_result.value().state;

            QVERIFY((static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
            for (int tile_index = 0; tile_index < state.maxTiles(); ++tile_index) {
                QVERIFY(state.shouldBeDisplayedInMulticolor2(tile_index));
            }
            for (const uint8_t tile_color : state.tileColors()) {
                QVERIFY((tile_color & 0x0FU) >= 8U);
            }
            for (const uint8_t color_map_entry : state.colorMap()) {
                QVERIFY((color_map_entry & 0x0FU) >= 8U);
            }

            const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
            QCOMPARE(rendered.size(), QSize(16, 16));
            for (int y = 0; y < rendered.height(); ++y) {
                const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(rendered.constScanLine(y)));
                for (int pair = 0; pair < rendered.width() / 2; ++pair) {
                    QCOMPARE(line[pair * 2], line[(pair * 2) + 1]);
                }
            }
        }
    }
}

void TestImageConverter::testVicModesAndArbitraryWxHTiles_data()
{
    QTest::addColumn<int>("char_mode");
    QTest::addColumn<int>("foreground_mode");
    QTest::addColumn<QSize>("tile_size");

    static constexpr std::array<std::pair<const char*, int>, 3> kCharModes = { {
        { "HiRes", static_cast<int>(State::CHARACTER_MODE_HIRES) },
        { "Multicolor", static_cast<int>(State::CHARACTER_MODE_MULTICOLOR) },
        { "ExtendedColor", static_cast<int>(State::CHARACTER_MODE_EXTENDED_COLOR) },
    } };
    static constexpr std::array<std::pair<const char*, int>, 3> kForegroundModes = { {
        { "Global", static_cast<int>(State::FOREGROUND_COLOR_GLOBAL) },
        { "PerTile", static_cast<int>(State::FOREGROUND_COLOR_PER_TILE) },
        { "PerChar", static_cast<int>(State::FOREGROUND_COLOR_PER_CHAR) },
    } };
    static constexpr std::array<QSize, 2> kTileSizes = { QSize(1, 1), QSize(2, 2) };

    for (const auto& [char_mode_name, char_mode_value] : kCharModes) {
        for (const auto& [foreground_mode_name, foreground_mode_value] : kForegroundModes) {
            for (const QSize& tile_size : kTileSizes) {
                const QByteArray name = QByteArray(char_mode_name) + "_" + QByteArray(foreground_mode_name)
                    + "_" + QByteArray::number(tile_size.width()) + "x" + QByteArray::number(tile_size.height());
                QTest::newRow(name.constData()) << char_mode_value << foreground_mode_value << tile_size;
            }
        }
    }
}

void TestImageConverter::testVicModesAndArbitraryWxHTiles()
{
    QFETCH(int, char_mode);
    QFETCH(int, foreground_mode);
    QFETCH(QSize, tile_size);

    // 32x16 image (4x2 chars) -> two 2x2 tiles with identical geometry but different fg colors (2 vs 5).
    QImage source_image(32, 16, QImage::Format_ARGB32);
    source_image.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            if ((((x / 2) + y) & 1) != 0) {
                source_image.setPixelColor(x, y, Palette::getColor(2)); // Red
                source_image.setPixelColor(x + 16, y, Palette::getColor(5)); // Green
            }
        }
    }

    const QString document_name = QStringLiteral("/tmp/test_sprite.png");
    vchar64::ImageConversionOptions options;
    options.characterMode = static_cast<State::CharacterMode>(char_mode);
    options.foregroundColorMode = static_cast<State::ForegroundColorMode>(foreground_mode);
    options.tileSize = tile_size;
    options.scaleMode = vchar64::ImageScaleMode::kOriginal;

    const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
        source_image,
        options,
        document_name);
    QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));

    const State& state = *convert_result.value().state;
    QVERIFY(state.isArbitraryTileLayout());
    QCOMPARE(state.tileProperties().size, tile_size);
    QCOMPARE(state.tileProperties().interleaved, 1);
    QCOMPARE(
        state.tileTable().size(),
        static_cast<size_t>(state.maxTiles() * tile_size.width() * tile_size.height()));
    QCOMPARE(state.getLoadedFilename(), document_name);
    QVERIFY(!state.isModified());
    QVERIFY(state.undoStack()->isClean());

    if (foreground_mode == static_cast<int>(State::FOREGROUND_COLOR_GLOBAL)) {
        const uint8_t expected_foreground = convert_result.value().stats.resolvedGlobalForeground;
        if (char_mode == static_cast<int>(State::CHARACTER_MODE_MULTICOLOR)) {
            QVERIFY((expected_foreground & 0x0FU) >= 8U);
        }
        QCOMPARE(static_cast<uint8_t>(state.getGlobalColorForPen(State::PEN_FOREGROUND)), expected_foreground);
        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QVERIFY(!rendered.isNull());
    }

    if (tile_size == QSize(2, 2) && foreground_mode == static_cast<int>(State::FOREGROUND_COLOR_PER_CHAR)) {
        vchar64::ImageConversionOptions shared_bg_options = options;
        shared_bg_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        shared_bg_options.manualBgColors = { 0U, 11U, 12U, 15U };
        const vchar64::Result<vchar64::ImageConversionOutput> per_char_result = vchar64::convertImageToState(
            source_image,
            shared_bg_options,
            document_name);
        QVERIFY(per_char_result.isOk());

        vchar64::ImageConversionOptions per_tile_options = shared_bg_options;
        per_tile_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        const vchar64::Result<vchar64::ImageConversionOutput> per_tile_result = vchar64::convertImageToState(
            source_image,
            per_tile_options,
            document_name);
        QVERIFY(per_tile_result.isOk());
        QVERIFY(per_char_result.value().stats.finalTileCount < per_tile_result.value().stats.finalTileCount);
    }
}

void TestImageConverter::testScaleModesAspectAndSourceFormats()
{
    QImage base_image(24, 16, QImage::Format_ARGB32);
    base_image.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 12; ++x) {
            base_image.setPixelColor(x, y, Palette::getColor(1));
        }
    }

    // kFitC64Screen dimensions in Hi-Res vs Multicolor (doubleWideSourcePixels true vs false).
    {
        vchar64::ImageConversionOptions hires_fit_options;
        hires_fit_options.characterMode = State::CHARACTER_MODE_HIRES;
        hires_fit_options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(base_image, hires_fit_options);
        QVERIFY(preview_result.isOk());
        QCOMPARE(preview_result.value().size(), QSize(320, 200));
        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            base_image,
            hires_fit_options);
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().state->mapSize(), QSize(40, 25));

        vchar64::ImageConversionOptions multicolor_options = hires_fit_options;
        multicolor_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        multicolor_options.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> double_wide_preview_result = vchar64::prepareSourcePreviewImage(
            base_image,
            multicolor_options);
        QVERIFY(double_wide_preview_result.isOk());
        QCOMPARE(double_wide_preview_result.value().size(), QSize(160, 200));
        const vchar64::Result<vchar64::ImageConversionOutput> double_wide_convert_result = vchar64::convertImageToState(
            base_image,
            multicolor_options);
        QVERIFY(double_wide_convert_result.isOk());
        QCOMPARE(double_wide_convert_result.value().state->mapSize(), QSize(40, 25));

        multicolor_options.doubleWideSourcePixels = false;
        const vchar64::Result<QImage> display_width_preview_result = vchar64::prepareSourcePreviewImage(
            base_image,
            multicolor_options);
        QVERIFY(display_width_preview_result.isOk());
        QCOMPARE(display_width_preview_result.value().size(), QSize(320, 200));
    }

    // kOriginal non-multiple 13x11 px edge padding and snapping.
    {
        QImage odd_sized_image(13, 11, QImage::Format_ARGB32);
        odd_sized_image.fill(Palette::getColor(1).rgba());
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.alphaMatteColor = 6U;

        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(odd_sized_image, options);
        QVERIFY(preview_result.isOk());
        QCOMPARE(preview_result.value().size(), QSize(16, 16));
        QCOMPARE(preview_result.value().pixelColor(15, 15).rgba(), Palette::getColor(6).rgba());

        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> multicolor_preview_result = vchar64::prepareSourcePreviewImage(
            odd_sized_image,
            options);
        QVERIFY(multicolor_preview_result.isOk());
        QCOMPARE(multicolor_preview_result.value().size(), QSize(16, 16)); // ceil(13/4)=4 chars -> 16px, ceil(11/8)=2 chars -> 16px.
        const vchar64::Result<vchar64::ImageConversionOutput> multicolor_convert_result = vchar64::convertImageToState(
            odd_sized_image,
            options);
        QVERIFY(multicolor_convert_result.isOk());
        QCOMPARE(multicolor_convert_result.value().state->mapSize(), QSize(4, 2));
    }

    // kOriginal 3x2 chars (24x16 px) with 2x2 tile size -> 2x1 tiles.
    {
        vchar64::ImageConversionOptions tile_options;
        tile_options.characterMode = State::CHARACTER_MODE_HIRES;
        tile_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        tile_options.tileSize = QSize(2, 2);
        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            base_image,
            tile_options);
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().state->mapSize(), QSize(2, 1));
    }

    // Non-ARGB32 input formats convert cleanly and match ARGB32.
    {
        QImage indexed8(16, 16, QImage::Format_Indexed8);
        indexed8.setColorCount(2);
        indexed8.setColor(0, Palette::getColor(0).rgba());
        indexed8.setColor(1, Palette::getColor(1).rgba());
        indexed8.fill(0);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                indexed8.setPixel(x, y, 1);
            }
        }
        const QImage reference_argb = indexed8.convertToFormat(QImage::Format_ARGB32);
        const QImage rgb32 = reference_argb.convertToFormat(QImage::Format_RGB32);
        const QImage gray8 = reference_argb.convertToFormat(QImage::Format_Grayscale8);
        const QImage premultiplied = reference_argb.convertToFormat(QImage::Format_ARGB32_Premultiplied);

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;

        const vchar64::Result<vchar64::ImageConversionOutput> reference_result = vchar64::convertImageToState(
            reference_argb,
            options);
        QVERIFY(reference_result.isOk());

        for (const QImage& formatted_image : { indexed8, rgb32, premultiplied }) {
            const vchar64::Result<vchar64::ImageConversionOutput> format_result = vchar64::convertImageToState(
                formatted_image,
                options);
            QVERIFY(format_result.isOk());
            AssertBuffersMatch(*format_result.value().state, *reference_result.value().state);
        }
        const vchar64::Result<vchar64::ImageConversionOutput> gray_result = vchar64::convertImageToState(
            gray8,
            options);
        QVERIFY(gray_result.isOk());
    }
}

void TestImageConverter::testCropRegionAndPreserveFullCanvas()
{
    QImage source_image = MakeSolidBlockPatternImage(40, 25, 4, 8);
    vchar64::ImageConversionOptions options;
    options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
    options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    options.doubleWideSourcePixels = true;
    options.tileSize = QSize(2, 2);
    options.sourceCharRegion = QRect(-3, 4, 13, 8); // Intersects to (0, 4, 10, 8)
    options.preserveFullCanvasMap = false;

    const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(source_image, options);
    QVERIFY(preview.isOk());
    QCOMPARE(preview.value().size(), QSize(160, 200));

    const vchar64::Result<vchar64::ImageConversionOutput> cropped = vchar64::convertImageToState(source_image, options);
    QVERIFY(cropped.isOk());
    QCOMPARE(cropped.value().stats.mapSizeChars, QSize(10, 8));
    QCOMPARE(cropped.value().stats.mapSizeTiles, QSize(5, 4));
    QCOMPARE(cropped.value().state->mapSize(), QSize(5, 4));

    // Completely out-of-bounds crop fails cleanly.
    vchar64::ImageConversionOptions bad_crop_options = options;
    bad_crop_options.sourceCharRegion = QRect(100, 100, 5, 5);
    QCOMPARE(
        vchar64::convertImageToState(source_image, bad_crop_options).error().code,
        vchar64::ErrorCode::InvalidDimensions);

    // preserveFullCanvasMap == true on 40x25 1x1 crop leaves unselected cells at tile 0 and colorMap >= 8.
    vchar64::ImageConversionOptions full_canvas_options = options;
    full_canvas_options.tileSize = QSize(1, 1);
    full_canvas_options.sourceCharRegion = QRect(5, 4, 10, 8);
    full_canvas_options.preserveFullCanvasMap = true;
    const vchar64::Result<vchar64::ImageConversionOutput> full_result = vchar64::convertImageToState(
        source_image,
        full_canvas_options);
    QVERIFY(full_result.isOk());
    const State& full_state = *full_result.value().state;
    QCOMPARE(full_state.mapSize(), QSize(40, 25));

    const State::MapBuffer& map = full_state.map();
    const State::ColorMapBuffer& color_map = full_state.colorMap();
    const QImage full_rendered = DocumentImageRenderer::renderMap(full_state, 0, false);
    QCOMPARE(full_rendered.size(), QSize(40 * 8, 25 * 8));
    const QRgb expected_bg_rgb = Palette::getColor(full_result.value().stats.resolvedBgColors[0]).rgba();
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t cell_index = static_cast<size_t>((y * 40) + x);
            QVERIFY((color_map[cell_index] & 0x0FU) >= 8U);
            if (!full_canvas_options.sourceCharRegion.contains(x, y)) {
                QCOMPARE(map[cell_index], uint16_t { 0U });
                for (int local_y = 0; local_y < 8; ++local_y) {
                    const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(
                        full_rendered.constScanLine((y * 8) + local_y)));
                    for (int local_x = 0; local_x < 8; ++local_x) {
                        QCOMPARE(line[(x * 8) + local_x], expected_bg_rgb);
                    }
                }
            }
        }
    }

    // preserveFullCanvasMap with forceFitCharLimit == true (> 256 unique glyphs) keeps
    // unselected cells blank $D021 background even after lossy char merging.
    {
        const QImage rich_multicolor_image = MakeSolidBlockPatternImage(20, 16, 4, 8);
        vchar64::ImageConversionOptions force_fit_full_options;
        force_fit_full_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        force_fit_full_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        force_fit_full_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        force_fit_full_options.doubleWideSourcePixels = true;
        force_fit_full_options.tileSize = QSize(1, 1);
        force_fit_full_options.sourceCharRegion = QRect(1, 1, 18, 15);
        force_fit_full_options.preserveFullCanvasMap = true;
        force_fit_full_options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> force_fit_result = vchar64::convertImageToState(
            rich_multicolor_image,
            force_fit_full_options);
        QVERIFY(force_fit_result.isOk());
        QVERIFY(!force_fit_result.value().stats.exceededCharLimit);
        const QImage force_fit_rendered = DocumentImageRenderer::renderMap(*force_fit_result.value().state, 0, false);
        const QRgb force_fit_bg_rgb = Palette::getColor(force_fit_result.value().stats.resolvedBgColors[0]).rgba();
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 20; ++x) {
                if (force_fit_full_options.sourceCharRegion.contains(x, y)) {
                    continue;
                }
                for (int local_y = 0; local_y < 8; ++local_y) {
                    const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(
                        force_fit_rendered.constScanLine((y * 8) + local_y)));
                    for (int local_x = 0; local_x < 8; ++local_x) {
                        QCOMPARE(line[(x * 8) + local_x], force_fit_bg_rgb);
                    }
                }
            }
        }
    }
}

void TestImageConverter::testColorAdjustmentsAndAlphaMatteNoHalo()
{
    QImage colorful(16, 16, QImage::Format_ARGB32);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            colorful.setPixelColor(x, y, QColor(200, 90, 40));
        }
    }

    // Saturation -100 -> exact Rec. 709 grayscale (R == G == B).
    {
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.adjustments.saturation = -100;
        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(colorful, options);
        QVERIFY(preview_result.isOk());
        const QColor pixel_color = preview_result.value().pixelColor(0, 0);
        QCOMPARE(pixel_color.red(), pixel_color.green());
        QCOMPARE(pixel_color.green(), pixel_color.blue());
    }

    // Brightness +100 -> White (1), -100 -> Black (0).
    {
        vchar64::ImageConversionOptions brightness_options;
        brightness_options.characterMode = State::CHARACTER_MODE_HIRES;
        brightness_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        brightness_options.adjustments.brightness = 100;
        const vchar64::Result<vchar64::ImageConversionOutput> bright = vchar64::convertImageToState(
            colorful,
            brightness_options);
        QVERIFY(bright.isOk());
        QCOMPARE(bright.value().stats.resolvedBgColors[0], uint8_t { 1U });

        brightness_options.adjustments.brightness = -100;
        const vchar64::Result<vchar64::ImageConversionOutput> dark = vchar64::convertImageToState(
            colorful,
            brightness_options);
        QVERIFY(dark.isOk());
        QCOMPARE(dark.value().stats.resolvedBgColors[0], uint8_t { 0U });
    }

    // Contrast & Gamma shift midtones monotonically.
    {
        QImage midtone_image(8, 8, QImage::Format_ARGB32);
        midtone_image.fill(QColor(96, 96, 96));

        vchar64::ImageConversionOptions options;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.adjustments.gamma = 0.20;
        const vchar64::Result<QImage> bright_gamma_res = vchar64::prepareSourcePreviewImage(midtone_image, options);
        QVERIFY2(bright_gamma_res.isOk(), qPrintable(bright_gamma_res.errorMessage()));
        const int bright_gamma_red = bright_gamma_res.value().pixelColor(0, 0).red();
        options.adjustments.gamma = 3.00;
        const vchar64::Result<QImage> dark_gamma_res = vchar64::prepareSourcePreviewImage(midtone_image, options);
        QVERIFY2(dark_gamma_res.isOk(), qPrintable(dark_gamma_res.errorMessage()));
        const int dark_gamma_red = dark_gamma_res.value().pixelColor(0, 0).red();
        QVERIFY(bright_gamma_red > 96);
        QVERIFY(dark_gamma_red < 96);

        options.adjustments.gamma = 1.0;
        options.adjustments.contrast = 100;
        const vchar64::Result<QImage> high_contrast_res = vchar64::prepareSourcePreviewImage(midtone_image, options);
        QVERIFY2(high_contrast_res.isOk(), qPrintable(high_contrast_res.errorMessage()));
        const int high_contrast_red = high_contrast_res.value().pixelColor(0, 0).red();
        QVERIFY(high_contrast_red < 96);
    }

    // Transparent PNG with hidden black/magenta RGB next to opaque white -> zero dark/magenta fringe when scaled smoothly over White matte (1).
    {
        QImage alpha_source(16, 16, QImage::Format_ARGB32);
        for (int y = 0; y < 16; ++y) {
            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(alpha_source.scanLine(y)));
            for (int x = 0; x < 16; ++x) {
                if (x < 8) {
                    line[x] = (y < 8) ? qRgba(0, 0, 0, 0) : qRgba(255, 0, 255, 0);
                } else {
                    line[x] = qRgba(255, 255, 255, 255);
                }
            }
        }

        vchar64::ImageConversionOptions matte_options;
        matte_options.characterMode = State::CHARACTER_MODE_HIRES;
        matte_options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        matte_options.customCharSize = QSize(4, 4);
        matte_options.smoothScaling = true;
        matte_options.alphaMatteColor = 1U; // White

        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(alpha_source, matte_options);
        QVERIFY(preview_result.isOk());
        for (int y = 0; y < preview_result.value().height(); ++y) {
            for (int x = 0; x < preview_result.value().width(); ++x) {
                QCOMPARE(preview_result.value().pixelColor(x, y), QColor(255, 255, 255));
            }
        }

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            alpha_source,
            matte_options);
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.resolvedBgColors[0], uint8_t { 1U });
        const QImage rendered = DocumentImageRenderer::renderMap(*convert_result.value().state, 0, false);
        for (int y = 0; y < rendered.height(); ++y) {
            for (int x = 0; x < rendered.width(); ++x) {
                QCOMPARE(rendered.pixelColor(x, y), QColor(255, 255, 255));
            }
        }
    }
}

void TestImageConverter::testCellAwareDitheringAndColorMetrics()
{
    QImage gradient(16, 16, QImage::Format_ARGB32);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const int gray_value = std::clamp(((y * 16) + x), 0, 255);
            gradient.setPixelColor(x, y, QColor(gray_value, gray_value, gray_value));
        }
    }

    // ditherStrength == 0 produces bit-identical output to kNone.
    vchar64::ImageConversionOptions base_options;
    base_options.characterMode = State::CHARACTER_MODE_HIRES;
    base_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    base_options.registerMode = vchar64::RegisterSelectionMode::kManual;
    base_options.manualBgColors = { 0U, 11U, 12U, 15U };
    base_options.ditherMode = vchar64::ImageDitherMode::kNone;
    const vchar64::Result<vchar64::ImageConversionOutput> reference_none_result = vchar64::convertImageToState(
        gradient,
        base_options);
    QVERIFY(reference_none_result.isOk());

    for (const vchar64::ImageDitherMode mode : {
             vchar64::ImageDitherMode::kFloydSteinberg,
             vchar64::ImageDitherMode::kBayer2x2,
             vchar64::ImageDitherMode::kBayer4x4,
         }) {
        vchar64::ImageConversionOptions zero_strength_options = base_options;
        zero_strength_options.ditherMode = mode;
        zero_strength_options.ditherStrength = 0;
        const vchar64::Result<vchar64::ImageConversionOutput> zero_result = vchar64::convertImageToState(
            gradient,
            zero_strength_options);
        QVERIFY(zero_result.isOk());
        AssertBuffersMatch(*zero_result.value().state, *reference_none_result.value().state);
    }

    // Smooth gradient across an 8x8 Hi-Res cell with Floyd-Steinberg & Bayer 4x4 produces mixed bits.
    QImage single_cell(8, 8, QImage::Format_ARGB32);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int gray_value = 90 + ((y * 8 + x) / 2); // Clustered around midtone between Black (0) & White (1)
            single_cell.setPixelColor(x, y, QColor(gray_value, gray_value, gray_value));
        }
    }
    for (const vchar64::ImageDitherMode mode : {
             vchar64::ImageDitherMode::kFloydSteinberg,
             vchar64::ImageDitherMode::kBayer2x2,
             vchar64::ImageDitherMode::kBayer4x4,
         }) {
        vchar64::ImageConversionOptions dither_options = base_options;
        dither_options.ditherMode = mode;
        dither_options.ditherStrength = 100;
        dither_options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        dither_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        dither_options.manualBgColors = { 0U, 11U, 12U, 15U };
        dither_options.manualGlobalForeground = 1U;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            single_cell,
            dither_options);
        QVERIFY(convert_result.isOk());
        const State& state = *convert_result.value().state;
        bool has_mixed_bits = false;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = state.charset()[static_cast<size_t>(row)];
            if (row_byte != 0x00U && row_byte != 0xFFU) {
                has_mixed_bits = true;
            }
        }
        QVERIFY(has_mixed_bits);
    }

    // Multicolor cell-aware Floyd-Steinberg steps over 4x8 fat pixels cleanly.
    {
        vchar64::ImageConversionOptions multicolor_fs_options = base_options;
        multicolor_fs_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        multicolor_fs_options.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        multicolor_fs_options.ditherStrength = 100;
        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            gradient,
            multicolor_fs_options);
        QVERIFY(convert_result.isOk());
        const QImage rendered = DocumentImageRenderer::renderMap(*convert_result.value().state, 0, false);
        for (int y = 0; y < rendered.height(); ++y) {
            const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(rendered.constScanLine(y)));
            for (int pair = 0; pair < rendered.width() / 2; ++pair) {
                QCOMPARE(line[pair * 2], line[(pair * 2) + 1]);
            }
        }
    }

    // Color metrics (Lab, WeightedRgb, Luminance) + monotonic Rec. 709 luma check.
    {
        QImage ramp(32, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 32; ++x) {
                const int luma_value = (x * 255) / 31;
                ramp.setPixelColor(x, y, QColor(luma_value, luma_value, luma_value));
            }
        }
        for (const vchar64::ColorDistanceMetric metric : {
                 vchar64::ColorDistanceMetric::kPerceptualLab,
                 vchar64::ColorDistanceMetric::kWeightedRgb,
                 vchar64::ColorDistanceMetric::kLuminance,
             }) {
            vchar64::ImageConversionOptions metric_options;
            metric_options.characterMode = State::CHARACTER_MODE_HIRES;
            metric_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
            metric_options.colorMetric = metric;
            const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
                ramp,
                metric_options);
            QVERIFY(convert_result.isOk());
            if (metric == vchar64::ColorDistanceMetric::kLuminance) {
                const QImage rendered = DocumentImageRenderer::renderMap(*convert_result.value().state, 0, false);
                QCOMPARE(rendered.size(), QSize(32, 8));
                double previous_cell_luma = -1.0;
                for (int cell_x = 0; cell_x < 4; ++cell_x) {
                    double cell_luma_sum = 0.0;
                    for (int local_x = 0; local_x < 8; ++local_x) {
                        const QRgb pixel_rgb = rendered.pixel((cell_x * 8) + local_x, 0);
                        const double column_luma = (0.2126 * qRed(pixel_rgb))
                            + (0.7152 * qGreen(pixel_rgb))
                            + (0.0722 * qBlue(pixel_rgb));
                        cell_luma_sum += column_luma;
                    }
                    const double average_cell_luma = cell_luma_sum / 8.0;
                    QVERIFY(average_cell_luma >= previous_cell_luma - 1e-6);
                    previous_cell_luma = average_cell_luma;
                }
                const QRgb left_pixel = rendered.pixel(0, 0);
                const QRgb right_pixel = rendered.pixel(31, 0);
                const double left_luma = (0.2126 * qRed(left_pixel))
                    + (0.7152 * qGreen(left_pixel))
                    + (0.0722 * qBlue(left_pixel));
                const double right_luma = (0.2126 * qRed(right_pixel))
                    + (0.7152 * qGreen(right_pixel))
                    + (0.0722 * qBlue(right_pixel));
                QVERIFY(right_luma > left_luma);
            }
        }
    }

    // ditherStrength == 0 matches kNone bit-for-bit on Koala / indexed cell path (use_koala_cell_path == true).
    {
        vchar64::IndexedC64Image indexed_koala;
        indexed_koala.width = 16;
        indexed_koala.height = 16;
        indexed_koala.doubleWidePixels = true;
        indexed_koala.pixels.resize(16U * 16U, 0U);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                indexed_koala.pixels[static_cast<size_t>((y * 16) + x)] = static_cast<uint8_t>(static_cast<unsigned int>(x + y) & 0x0FU);
            }
        }

        for (const vchar64::ColorDistanceMetric metric : {
                 vchar64::ColorDistanceMetric::kLuminance,
                 vchar64::ColorDistanceMetric::kPaletteCycle,
                 vchar64::ColorDistanceMetric::kNeighbor,
             }) {
            vchar64::ImageConversionOptions none_dither_options;
            none_dither_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            none_dither_options.doubleWideSourcePixels = true;
            none_dither_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
            none_dither_options.colorMetric = metric;
            none_dither_options.ditherMode = vchar64::ImageDitherMode::kNone;
            const vchar64::Result<vchar64::ImageConversionOutput> reference_indexed_result = vchar64::convertIndexedToState(
                indexed_koala,
                none_dither_options);
            QVERIFY(reference_indexed_result.isOk());

            for (const vchar64::ImageDitherMode mode : {
                     vchar64::ImageDitherMode::kFloydSteinberg,
                     vchar64::ImageDitherMode::kBayer2x2,
                     vchar64::ImageDitherMode::kBayer4x4,
                 }) {
                vchar64::ImageConversionOptions zero_indexed_options = none_dither_options;
                zero_indexed_options.ditherMode = mode;
                zero_indexed_options.ditherStrength = 0;
                const vchar64::Result<vchar64::ImageConversionOutput> zero_indexed_result = vchar64::convertIndexedToState(
                    indexed_koala,
                    zero_indexed_options);
                QVERIFY(zero_indexed_result.isOk());
                AssertBuffersMatch(*zero_indexed_result.value().state, *reference_indexed_result.value().state);
            }
        }
    }
}

void TestImageConverter::testEcmBankEncodingAnd64CharCap()
{
    // Identical 8x8 cross pattern over 4 distinct backgrounds -> <= 2 physical chars, 4 banks (0x00, 0x40, 0x80, 0xC0), >= 4 tiles.
    {
        QImage ecm_image(32, 8, QImage::Format_ARGB32);
        static constexpr std::array<uint8_t, 4> kBackgroundColors = { 0U, 6U, 2U, 5U };
        for (int cell = 0; cell < 4; ++cell) {
            const QRgb background_rgb = Palette::getColor(kBackgroundColors[static_cast<size_t>(cell)]).rgba();
            const QRgb foreground_rgb = Palette::getColor(1).rgba();
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const bool is_cross = (x == 3 || x == 4 || y == 3 || y == 4);
                    ecm_image.setPixelColor((cell * 8) + x, y, QColor::fromRgba(is_cross ? foreground_rgb : background_rgb));
                }
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = kBackgroundColors;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            ecm_image,
            options);
        QVERIFY(convert_result.isOk());
        QVERIFY(convert_result.value().stats.finalCharCount <= 2);
        QVERIFY(convert_result.value().stats.finalTileCount >= 4);

        const std::vector<uint16_t>& tile_table = convert_result.value().state->tileTable();
        std::array<bool, 4> seen_banks { };
        for (const uint16_t entry : tile_table) {
            seen_banks[(static_cast<unsigned int>(entry) >> 6U) & 0x03U] = true;
        }
        QVERIFY(seen_banks[0] && seen_banks[1] && seen_banks[2] && seen_banks[3]);
    }

    // > 64 unique glyphs (12x8 = 96 distinct blocks): overflow clamping vs opt-in force fit.
    {
        const QImage rich_ecm_image = MakeSolidBlockPatternImage(12, 8, 8, 8);
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> overflow_result = vchar64::convertImageToState(
            rich_ecm_image,
            options);
        QVERIFY(overflow_result.isOk());
        QCOMPARE(overflow_result.value().stats.charLimit, 64);
        QVERIFY(overflow_result.value().stats.exceededCharLimit);
        QCOMPARE(overflow_result.value().stats.finalCharCount, 64);
        for (const uint16_t entry : overflow_result.value().state->tileTable()) {
            QVERIFY((entry & 0x3FU) < 64U);
        }

        options.deduplicateChars = true;
        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted_result = vchar64::convertImageToState(
            rich_ecm_image,
            options);
        QVERIFY(fitted_result.isOk());
        QVERIFY(!fitted_result.value().stats.exceededCharLimit);
        QVERIFY(fitted_result.value().stats.finalCharCount <= 64);
        QVERIFY(fitted_result.value().stats.mergedCharsCount > 0);
        const QImage rendered = DocumentImageRenderer::renderMap(*fitted_result.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(96, 64));
    }
}

void TestImageConverter::testDeduplicationAndOptInForceFitBudgets()
{
    // 300 unique 8x8 chars (20x15 grid).
    {
        const QImage rich_image = MakeSolidBlockPatternImage(20, 15, 8, 8);
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> overflow_result = vchar64::convertImageToState(
            rich_image,
            options);
        QVERIFY(overflow_result.isOk());
        QVERIFY(overflow_result.value().state != nullptr);
        QVERIFY(overflow_result.value().stats.exceededCharLimit);
        QCOMPARE(overflow_result.value().stats.finalCharCount, 256);

        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted_result = vchar64::convertImageToState(
            rich_image,
            options);
        QVERIFY(fitted_result.isOk());
        QVERIFY(!fitted_result.value().stats.exceededCharLimit);
        QVERIFY(fitted_result.value().stats.finalCharCount <= 256);
        QVERIFY(fitted_result.value().stats.mergedCharsCount >= 44);

        vchar64::ImageConversionOptions no_dedup_options = options;
        no_dedup_options.deduplicateChars = false;
        const vchar64::Result<vchar64::ImageConversionOutput> no_dedup_result = vchar64::convertImageToState(
            rich_image,
            no_dedup_options);
        QVERIFY(no_dedup_result.isOk());
        QVERIFY(no_dedup_result.value().stats.exceededCharLimit);

        vchar64::ImageConversionOptions cap32_options = options;
        cap32_options.maxChars = 32;
        const vchar64::Result<vchar64::ImageConversionOutput> cap32_result = vchar64::convertImageToState(
            rich_image,
            cap32_options);
        QVERIFY(cap32_result.isOk());
        QVERIFY(cap32_result.value().stats.finalCharCount <= 32);
    }

    // Multicolor 2bpp CIELAB pair distance prefers merging Black (00) with Red (2 = pen 11, popcount 64)
    // over White (1 = pen 10, popcount 32), whereas raw Hamming popcount would pick White.
    {
        // Build an indexed 4x1 char MC image with 3 unique glyphs: Black (cells 0-1, weight 2),
        // Red (cell 2, weight 1), and White (cell 3, weight 1), then force maxChars = 2.
        vchar64::IndexedC64Image multicolor_indexed;
        multicolor_indexed.width = 12;
        multicolor_indexed.height = 8;
        multicolor_indexed.doubleWidePixels = true;
        multicolor_indexed.pixels.resize(12U * 8U, 0U);
        // Resize to 16x8 (4 chars wide) so Black repeats twice (weight 2), keeping min_weight == 1 for all pairs.
        multicolor_indexed.width = 16;
        multicolor_indexed.pixels.assign(16U * 8U, 0U);
        for (int y = 0; y < 8; ++y) {
            for (int x = 8; x < 12; ++x) {
                multicolor_indexed.pixels[static_cast<size_t>((y * 16) + x)] = 9U;
            }
            for (int x = 12; x < 16; ++x) {
                multicolor_indexed.pixels[static_cast<size_t>((y * 16) + x)] = 1U; // White
            }
        }

        vchar64::ImageConversionOptions multicolor_fit_options;
        multicolor_fit_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        multicolor_fit_options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        multicolor_fit_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        multicolor_fit_options.manualBgColors = { 0U, 11U, 1U, 15U };
        multicolor_fit_options.manualGlobalForeground = 9U;
        // Overwrite cell 2 with Red (2 < 8) so VIC-II's 3-bit Color RAM encodes it directly without masking,
        // testing Black (0) vs Red (2) CIELAB proximity against Black (0) vs White (1).
        multicolor_fit_options.manualBgColors = { 0U, 11U, 1U, 15U };
        multicolor_fit_options.manualGlobalForeground = 2U; // Red (< 8)
        for (int y = 0; y < 8; ++y) {
            for (int x = 8; x < 12; ++x) {
                multicolor_indexed.pixels[static_cast<size_t>((y * 16) + x)] = 2U; // Red (pen 11 -> 0xFF, popcount 64 from 0x00)
            }
        }
        multicolor_fit_options.forceFitCharLimit = true;
        multicolor_fit_options.maxChars = 2;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(
            multicolor_indexed,
            multicolor_fit_options);
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.finalCharCount, 2);
        // Cell 2 (Red, 0xFF) must merge with Cell 0 (Black, 0x00), leaving White (0xAA) intact!
        const State::MapBuffer& map = convert_result.value().state->map();
        QCOMPARE(map[0], map[2]);
        QVERIFY(map[3] != map[0]);
    }

    // Large > 1,024 unique glyphs (1,200 chars = 40x30) exercises pre-clustering fast path.
    {
        const QImage large_image = MakeSolidBlockPatternImage(40, 30, 8, 8);
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.forceFitCharLimit = true;
        QElapsedTimer timer;
        timer.start();
        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            large_image,
            options);
        QVERIFY(convert_result.isOk());
        QVERIFY(convert_result.value().stats.uniqueCharsBeforeMerge > 1024);
        QVERIFY(convert_result.value().stats.finalCharCount <= 256);
        QVERIFY(timer.elapsed() < 5000);
    }

    // > 1,024 unique 2x2 tiles (72x64 chars = 36x32 = 1,152 distinct 2x2 tiles) using <= 256 chars.
    {
        QImage tile_image(72 * 8, 64 * 8, QImage::Format_ARGB32);
        tile_image.fill(Palette::getColor(0).rgba());
        const QRgb foreground_rgb = Palette::getColor(1).rgba();
        // Use 16 distinct 8x8 glyph patterns arranged into 1,152 unique 2x2 combinations.
        for (int tile_y = 0; tile_y < 32; ++tile_y) {
            for (int tile_x = 0; tile_x < 36; ++tile_x) {
                const int tile_id = (tile_y * 36) + tile_x; // 0..1151 < 16^4 = 65536
                const std::array<int, 4> sub_cell_ids = {
                    tile_id & 0x0F,
                    (tile_id >> 4) & 0x0F,
                    (tile_id >> 8) & 0x0F,
                    ((tile_id >> 12) ^ (tile_id & 0x03)) & 0x0F,
                };
                for (int sub_y = 0; sub_y < 2; ++sub_y) {
                    for (int sub_x = 0; sub_x < 2; ++sub_x) {
                        const int pattern_id = sub_cell_ids[static_cast<size_t>((sub_y * 2) + sub_x)];
                        for (int local_y = 0; local_y < 8; ++local_y) {
                            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(
                                tile_image.scanLine((((tile_y * 2) + sub_y) * 8) + local_y)));
                            for (int local_x = 0; local_x < 8; ++local_x) {
                                if (((pattern_id >> (local_x % 4)) & 1) != 0 && local_y == (local_x % 4)) {
                                    line[(((tile_x * 2) + sub_x) * 8) + local_x] = foreground_rgb;
                                } else if (local_y == 7 && local_x <= pattern_id % 8) {
                                    line[(((tile_x * 2) + sub_x) * 8) + local_x] = foreground_rgb;
                                }
                            }
                        }
                    }
                }
            }
        }

        vchar64::ImageConversionOptions tile_limit_options;
        tile_limit_options.characterMode = State::CHARACTER_MODE_HIRES;
        tile_limit_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        tile_limit_options.tileSize = QSize(2, 2);
        tile_limit_options.forceFitTileLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> overflow_result = vchar64::convertImageToState(
            tile_image,
            tile_limit_options);
        QVERIFY(overflow_result.isOk());
        QVERIFY(overflow_result.value().stats.exceededTileLimit);
        QCOMPARE(overflow_result.value().state->maxTiles(), 1024);
        for (const uint16_t cell : overflow_result.value().state->map()) {
            QVERIFY(cell <= 1023U);
        }

        tile_limit_options.forceFitTileLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted_result = vchar64::convertImageToState(
            tile_image,
            tile_limit_options);
        QVERIFY(fitted_result.isOk());
        QVERIFY(!fitted_result.value().stats.exceededTileLimit);
        QVERIFY(fitted_result.value().stats.finalTileCount <= 1024);
        QVERIFY(fitted_result.value().stats.mergedTilesCount >= 128);
    }
}

void TestImageConverter::testRegisterSelectionAndManualPadding()
{
    QImage monochrome_image(16, 16, QImage::Format_ARGB32);
    monochrome_image.fill(Palette::getColor(2).rgba());

    vchar64::ImageConversionOptions options;
    options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
    options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;

    const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
        monochrome_image,
        options);
    QVERIFY(convert_result.isOk());
    const std::array<uint8_t, 4>& background_colors = convert_result.value().stats.resolvedBgColors;
    for (const uint8_t background_color : background_colors) {
        QVERIFY(background_color < 16U);
    }
    QCOMPARE(background_colors[0], uint8_t { 2U });
    QVERIFY(background_colors[0] != background_colors[1]
        && background_colors[1] != background_colors[2]
        && background_colors[2] != background_colors[3]);

    // kAutoMostUsedHigh prefers 8..15 for $D021..$D023.
    QImage high_color_image(16, 16, QImage::Format_ARGB32);
    high_color_image.fill(Palette::getColor(2).rgba());
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            high_color_image.setPixelColor(x, y, Palette::getColor(11));
        }
    }
    for (int y = 8; y < 16; ++y) {
        for (int x = 0; x < 8; ++x) {
            high_color_image.setPixelColor(x, y, Palette::getColor(12));
        }
    }
    for (int y = 0; y < 8; ++y) {
        for (int x = 8; x < 16; ++x) {
            high_color_image.setPixelColor(x, y, Palette::getColor(15));
        }
    }
    options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
    const vchar64::Result<vchar64::ImageConversionOutput> high_result = vchar64::convertImageToState(
        high_color_image,
        options);
    QVERIFY(high_result.isOk());
    QVERIFY(high_result.value().stats.resolvedBgColors[0] >= 8U);
    QVERIFY(high_result.value().stats.resolvedBgColors[1] >= 8U);
    QVERIFY(high_result.value().stats.resolvedBgColors[2] >= 8U);

    // kManual preserves manualBgColors & manualGlobalForeground (with | 0x08U in MC).
    options.registerMode = vchar64::RegisterSelectionMode::kManual;
    options.manualBgColors = { 6U, 14U, 3U, 1U };
    options.manualGlobalForeground = 5U;
    const vchar64::Result<vchar64::ImageConversionOutput> manual_result = vchar64::convertImageToState(
        high_color_image,
        options);
    QVERIFY(manual_result.isOk());
    QCOMPARE(manual_result.value().stats.resolvedBgColors, options.manualBgColors);
    QCOMPARE(manual_result.value().stats.resolvedGlobalForeground, uint8_t { 13U });
}

void TestImageConverter::testGoldenKoalaEndToEndParity()
{
    std::array<uint8_t, 8000> bitmap { };
    std::array<uint8_t, 1000> screen_ram { };
    std::array<uint8_t, 1000> color_ram { };
    screen_ram.fill(0xBCU); // $D022=11 (01), $D023=12 (10)
    color_ram.fill(0x02U); // $D800=2 (Red, 11)

    // Cell 0: MSB-first 2bpp pairs 00, 01, 10, 11 = 0x1B on row 0; all 11 (Red) elsewhere.
    bitmap[0] = 0x1BU;
    for (size_t row = 1U; row < 8U; ++row) {
        bitmap[row] = 0xFFU;
    }

    // Cell 1: High-index Color RAM (>= 8, e.g. 10 = Light Red) with unmasked upper nibble in colorRam.
    color_ram[1] = 0xFAU;
    for (size_t row = 0U; row < 8U; ++row) {
        bitmap[8U + row] = 0xFFU;
    }

    // 10,002-byte Koala defaults backgroundColor to 0.
    {
        QByteArray raw_10002 = BuildSyntheticKoalaPayload(bitmap, screen_ram, color_ram, 9U, false);
        QBuffer device(&raw_10002);
        QVERIFY(device.open(QIODevice::ReadOnly));
        const vchar64::Result<StateImport::KoalaBitmap> koala_result = StateImport::loadKoala(device);
        QVERIFY(koala_result.isOk());
        QCOMPARE(koala_result.value().backgroundColor, uint8_t { 0U });

        const vchar64::IndexedC64Image indexed_image = vchar64::decodeKoalaToIndexed(koala_result.value());
        QCOMPARE(indexed_image.width, 160);
        QCOMPARE(indexed_image.height, 200);
        QVERIFY(indexed_image.doubleWidePixels);
        QCOMPARE(indexed_image.pixels.size(), size_t { 32000U });
        QCOMPARE(indexed_image.pixels[0], uint8_t { 0U }); // 00 -> bg=0
        QCOMPARE(indexed_image.pixels[1], uint8_t { 11U }); // 01 -> scr_hi=11
        QCOMPARE(indexed_image.pixels[2], uint8_t { 12U }); // 10 -> scr_lo=12
        QCOMPARE(indexed_image.pixels[3], uint8_t { 2U }); // 11 -> col_ram=2
        QCOMPARE(indexed_image.pixels[4], uint8_t { 10U }); // Cell 1: 11 -> col_ram=10 (masked & 0x0FU)
    }

    // 10,003-byte Koala with explicit bg=0 and multiple metrics / modes.
    QByteArray raw_10003 = BuildSyntheticKoalaPayload(bitmap, screen_ram, color_ram, 0U, true);
    QBuffer device_10003(&raw_10003);
    QVERIFY(device_10003.open(QIODevice::ReadOnly));
    const vchar64::Result<StateImport::KoalaBitmap> koala_10003_result = StateImport::loadKoala(device_10003);
    QVERIFY(koala_10003_result.isOk());

    const vchar64::IndexedC64Image indexed = vchar64::decodeKoalaToIndexed(koala_10003_result.value());
    const vchar64::Result<QImage> preview = vchar64::renderIndexedPreviewImage(indexed);
    QVERIFY(preview.isOk());
    QCOMPARE(preview.value().size(), QSize(160, 200));

    for (const vchar64::ColorDistanceMetric metric : {
             vchar64::ColorDistanceMetric::kLuminance,
             vchar64::ColorDistanceMetric::kPaletteCycle,
             vchar64::ColorDistanceMetric::kNeighbor,
         }) {
        for (const State::ForegroundColorMode foreground_mode : {
                 State::FOREGROUND_COLOR_PER_TILE,
                 State::FOREGROUND_COLOR_PER_CHAR,
             }) {
            vchar64::ImageConversionOptions options;
            options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            options.doubleWideSourcePixels = true;
            options.foregroundColorMode = foreground_mode;
            options.colorMetric = metric;
            options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
            options.preferLowForeground = true;
            options.preserveFullCanvasMap = true;
            options.sourceCharRegion = QRect(0, 0, 10, 8);
            options.forceFitCharLimit = true;

            const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(
                indexed,
                options);
            QVERIFY(convert_result.isOk());
            QCOMPARE(convert_result.value().state->mapSize(), QSize(40, 25));
            QVERIFY(convert_result.value().stats.finalCharCount <= 256);
            for (const uint8_t color_map_entry : convert_result.value().state->colorMap()) {
                QVERIFY((color_map_entry & 0x0FU) >= 8U);
            }
        }
    }

    // Verify kNeighbor proximity fallback on 5+ color 4x8 cell (never silently drops isolated illegal pixels to pen 00).
    {
        vchar64::IndexedC64Image five_color_cell;
        five_color_cell.width = 4;
        five_color_cell.height = 8;
        five_color_cell.doubleWidePixels = true;
        five_color_cell.pixels.assign(32U, 2U); // Majority Red (< 8)
        five_color_cell.pixels[0] = 4U; // (0,0) = Violet (illegal)
        five_color_cell.pixels[1] = 5U; // (1,0) = Green (illegal)
        five_color_cell.pixels[4] = 6U; // (0,1) = Blue (illegal)
        five_color_cell.pixels[5] = 7U; // (1,1) = Yellow (illegal)

        vchar64::ImageConversionOptions neighbor_options;
        neighbor_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        neighbor_options.doubleWideSourcePixels = true;
        neighbor_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        neighbor_options.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        neighbor_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        neighbor_options.manualBgColors = { 1U, 15U, 13U, 0U }; // $D021=White, $D022=LtGrey, $D023=LtGreen

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(
            five_color_cell,
            neighbor_options);
        QVERIFY(convert_result.isOk());
        // (0,0) Violet must NOT drop to pen 00 (White = $D021); proximity fallback maps it to Red (pen 11).
        const uint8_t row0 = convert_result.value().state->charset()[0];
        const unsigned int first_pen = (static_cast<unsigned int>(row0) >> 6U) & 0x03U;
        QVERIFY(first_pen != 0U);
        QCOMPARE(first_pen, 3U);
    }

    // Verify kNeighbor maps high-index (>= 8) Color RAM foreground (e.g. Light Red = 10)
    // to pen 3 ((fg & 0x07U) | 0x08U) instead of smearing to bordering $D02x background pixels.
    {
        vchar64::IndexedC64Image high_color_cell;
        high_color_cell.width = 4;
        high_color_cell.height = 8;
        high_color_cell.doubleWidePixels = true;
        high_color_cell.pixels.assign(32U, 0U); // Border = $D021 (Black = 0)
        for (int y = 1; y < 7; ++y) {
            for (int x = 1; x < 3; ++x) {
                high_color_cell.pixels[static_cast<size_t>((y * 4) + x)] = 10U; // Light Red (10 >= 8)
            }
        }

        vchar64::ImageConversionOptions high_neighbor_options;
        high_neighbor_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        high_neighbor_options.doubleWideSourcePixels = true;
        high_neighbor_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        high_neighbor_options.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        high_neighbor_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        high_neighbor_options.manualBgColors = { 0U, 11U, 12U, 0U }; // $D021=0, $D022=11, $D023=12

        const vchar64::Result<vchar64::ImageConversionOutput> high_neighbor_result = vchar64::convertIndexedToState(
            high_color_cell,
            high_neighbor_options);
        QVERIFY(high_neighbor_result.isOk());
        const State& high_color_state = *high_neighbor_result.value().state;
        const uint8_t tile_color = high_color_state.tileColors()[0];
        QVERIFY((tile_color & 0x08U) != 0U);
        QCOMPARE(tile_color, static_cast<uint8_t>((tile_color & 0x07U) | 0x08U));
        QVERIFY((tile_color & 0x07U) != 0U);

        for (int y = 0; y < 8; ++y) {
            const uint8_t row_byte = high_color_state.charset()[static_cast<size_t>(y)];
            for (int x = 0; x < 4; ++x) {
                const unsigned int pen = (static_cast<unsigned int>(row_byte) >> static_cast<unsigned int>(6 - (x * 2))) & 0x03U;
                const bool is_interior = (y >= 1 && y <= 6 && x >= 1 && x <= 2);
                QCOMPARE(pen, is_interior ? 3U : 0U);
            }
        }
    }

    // Verify preferLowForeground == true vs false on cell dominated by color >= 8 alongside lower-count color < 8.
    {
        vchar64::IndexedC64Image low_foreground_cell;
        low_foreground_cell.width = 4;
        low_foreground_cell.height = 8;
        low_foreground_cell.doubleWidePixels = true;
        low_foreground_cell.pixels.assign(32U, 10U); // 30 pixels of Light Red (10, >= 8)
        low_foreground_cell.pixels[0] = 6U; // 2 pixels of Blue (6, < 8)
        low_foreground_cell.pixels[1] = 6U;

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.doubleWideSourcePixels = true;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        options.colorMetric = vchar64::ColorDistanceMetric::kLuminance;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 11U, 12U, 15U };

        options.preferLowForeground = true;
        const vchar64::Result<vchar64::ImageConversionOutput> low_result = vchar64::convertIndexedToState(
            low_foreground_cell,
            options);
        QVERIFY(low_result.isOk());
        QCOMPARE(static_cast<int>(low_result.value().state->tileColors()[0] & 0x07U), 6);

        options.preferLowForeground = false;
        const vchar64::Result<vchar64::ImageConversionOutput> high_result = vchar64::convertIndexedToState(
            low_foreground_cell,
            options);
        QVERIFY(high_result.isOk());
        QVERIFY(static_cast<int>(high_result.value().state->tileColors()[0] & 0x07U) != 6);
    }
}

void TestImageConverter::testEncodedPngBmpJpgRoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(qRgba(0, 0, 0, 0));
    for (int y = 4; y < 28; ++y) {
        for (int x = 4; x < 28; ++x) {
            image.setPixelColor(x, y, ((x + y) % 4 == 0) ? Palette::getColor(7) : Palette::getColor(2));
        }
    }

    for (const QString& extension : { QStringLiteral("png"), QStringLiteral("bmp"), QStringLiteral("jpg") }) {
        const QString path = temp_dir.filePath(QStringLiteral("sample.") + extension);
        QVERIFY(image.save(path));

        QImageReader reader(path);
        reader.setAutoTransform(true);
        const QImage loaded = reader.read();
        QVERIFY(!loaded.isNull());

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        options.customCharSize = QSize(4, 4);
        options.tileSize = QSize(2, 2);

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            loaded,
            options,
            path);
        QVERIFY(convert_result.isOk());
        const QImage rendered = DocumentImageRenderer::renderMap(*convert_result.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(32, 32));
    }
}

void TestImageConverter::testRepositoryImageFixtures()
{
    const auto load_fixture = [](const QString& filename) -> QImage {
        const QString full_path = QStringLiteral(SOURCE_DIR "/tests/") + filename;
        QImageReader reader(full_path);
        reader.setAutoTransform(true);
        return reader.read();
    };

    // 1. Hi-Res 2x2 RGBA PNG tileset: verifies Per-Char tile deduplication and halo-free alpha matte.
    {
        const QImage image = load_fixture(QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(128, 64));
        QVERIFY(image.hasAlphaChannel());

        vchar64::ImageConversionOptions per_char_options;
        per_char_options.characterMode = State::CHARACTER_MODE_HIRES;
        per_char_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        per_char_options.tileSize = QSize(2, 2);
        per_char_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        per_char_options.alphaMatteColor = 0U;

        const vchar64::Result<vchar64::ImageConversionOutput> per_char_result = vchar64::convertImageToState(
            image,
            per_char_options,
            QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(per_char_result.isOk());
        QCOMPARE(per_char_result.value().stats.mapSizeTiles, QSize(8, 4));
        QVERIFY(!per_char_result.value().stats.exceededCharLimit);
        QVERIFY(per_char_result.value().stats.finalTileCount <= 4);

        vchar64::ImageConversionOptions per_tile_options = per_char_options;
        per_tile_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        const vchar64::Result<vchar64::ImageConversionOutput> per_tile_result = vchar64::convertImageToState(
            image,
            per_tile_options,
            QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(per_tile_result.isOk());
        QVERIFY(per_char_result.value().stats.finalTileCount < per_tile_result.value().stats.finalTileCount);

        vchar64::ImageConversionOptions matte_options = per_char_options;
        matte_options.smoothScaling = true;
        matte_options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        matte_options.customCharSize = QSize(16, 8);
        matte_options.alphaMatteColor = 1U;
        const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(image, matte_options);
        QVERIFY(preview.isOk());
        QCOMPARE(preview.value().pixel(16, 0), Palette::getColor(1).rgba());
    }

    // 2. Native 160x200 double-wide Multicolor BMP scene: verifies 40x25 aspect and bit-3 flags.
    {
        const QImage image = load_fixture(QStringLiteral("test_multicolor_scene_160x200.bmp"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(160, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = true;
        options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
        options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_multicolor_scene_160x200.bmp"));
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.mapSizeChars, QSize(40, 25));
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        const State& state = *convert_result.value().state;
        QVERIFY((static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
        for (uint8_t color_entry : state.colorMap()) {
            QVERIFY((color_entry & 0x0FU) >= 8U);
        }
        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), QSize(320, 200));
    }

    // 3. Extended Color Mode 4-bank PNG: verifies <= 64 shared physical glyphs and all 4 0xC0 banks.
    {
        const QImage image = load_fixture(QStringLiteral("test_ecm_4bg_banks.png"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(128, 64));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 6U, 11U, 9U };

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_ecm_4bg_banks.png"));
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.mapSizeChars, QSize(16, 8));
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        QVERIFY(convert_result.value().stats.finalCharCount <= 16);

        std::array<bool, 4> banks_seen { false, false, false, false };
        for (const uint16_t entry : convert_result.value().state->tileTable()) {
            banks_seen[(entry >> 6U) & 0x03U] = true;
            QVERIFY((entry & 0x3FU) < static_cast<uint16_t>(State::ECM_CHAR_COUNT));
        }
        QVERIFY(banks_seen[0] && banks_seen[1] && banks_seen[2] && banks_seen[3]);
    }

    // 4. Colorful gradient JPEG: verifies Floyd-Steinberg dithering, >256 overflow, and opt-in force-fit.
    {
        const QImage image = load_fixture(QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(320, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        options.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        options.ditherStrength = 80;
        options.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> raw_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(raw_result.isOk());
        QVERIFY(raw_result.value().stats.exceededCharLimit);
        QVERIFY(raw_result.value().stats.uniqueCharsBeforeMerge > 256);

        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(fit_result.isOk());
        QVERIFY(!fit_result.value().stats.exceededCharLimit);
        QVERIFY(fit_result.value().stats.finalCharCount <= 256);
        QVERIFY(fit_result.value().stats.mergedCharsCount > 0);
    }

    // 5. Oversized 640x400 PNG test card: verifies Fit 40x25 smooth downscaling cleanly.
    {
        const QImage image = load_fixture(QStringLiteral("test_oversized_640x400_smooth.png"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(640, 400));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        options.smoothScaling = true;
        options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_oversized_640x400_smooth.png"));
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.mapSizeChars, QSize(40, 25));
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        const QImage rendered = DocumentImageRenderer::renderMap(*convert_result.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(320, 200));
    }

    // 6. Amiga OCS 32-color 12-bit copper + Boing sphere PNG: verifies Multicolor 2x2 Bayer dithering & force-fit.
    {
        const QImage image = load_fixture(QStringLiteral("test_amiga_ocs_copper_320x200.png"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(320, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.tileSize = QSize(2, 2);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.ditherMode = vchar64::ImageDitherMode::kBayer4x4;
        options.ditherStrength = 60;
        options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_amiga_ocs_copper_320x200.png"));
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.mapSizeTiles, QSize(20, 13));
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        QVERIFY(convert_result.value().stats.finalCharCount <= 256);
        QVERIFY((static_cast<unsigned int>(convert_result.value().state->getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
    }

    // 7. DOS EGA 16-color RGBI platformer BMP: verifies CIELAB vs Weighted RGB matching and 2x2 tile dedup.
    {
        const QImage image = load_fixture(QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(320, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.tileSize = QSize(2, 2);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.colorMetric = vchar64::ColorDistanceMetric::kPerceptualLab;
        options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> lab_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(lab_result.isOk());
        QVERIFY(!lab_result.value().stats.exceededCharLimit);
        QVERIFY(lab_result.value().stats.finalTileCount < (20 * 13));

        options.colorMetric = vchar64::ColorDistanceMetric::kWeightedRgb;
        const vchar64::Result<vchar64::ImageConversionOutput> rgb_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(rgb_result.isOk());
        QVERIFY(!rgb_result.value().stats.exceededCharLimit);
    }

    // 8. Atari ST 16-color 9-bit RPG tilemap PNG: verifies 2x2 tile dedup over cropped 20x12 RPG playfield.
    {
        const QImage image = load_fixture(QStringLiteral("test_atari_st_rpg_tileset_320x200.png"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(320, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.tileSize = QSize(2, 2);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.sourceCharRegion = QRect(0, 1, 40, 24);
        options.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_atari_st_rpg_tileset_320x200.png"));
        QVERIFY(convert_result.isOk());
        QCOMPARE(convert_result.value().stats.mapSizeTiles, QSize(20, 12));
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        QVERIFY(convert_result.value().stats.finalTileCount < 64);
    }

    // 9. DOS VGA Mode 13h 256-color corridor JPEG: verifies >256 overflow gating & opt-in force-fit.
    {
        const QImage image = load_fixture(QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(320, 200));

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        options.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        options.ditherStrength = 75;
        options.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> raw_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(raw_result.isOk());
        QVERIFY(raw_result.value().stats.exceededCharLimit);
        QVERIFY(raw_result.value().stats.uniqueCharsBeforeMerge > 256);

        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_result = vchar64::convertImageToState(
            image,
            options,
            QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(fit_result.isOk());
        QVERIFY(!fit_result.value().stats.exceededCharLimit);
        QVERIFY(fit_result.value().stats.finalCharCount <= 256);
        QVERIFY(fit_result.value().stats.mergedCharsCount > 0);
    }
}

void TestImageConverter::testBitmapHiResConversionAllColorModesAndDithering()
{
    // 1. PER_CHAR: Two adjacent 8x8 cells with disjoint 2-color pairs:
    // Cell (0,0): Blue (6) & Yellow (7); Cell (1,0): Green (5) & Light Red (10).
    // Verify lossless pixel match and canonical VmxLo < VmxHi polarity.
    {
        QImage source_image(16, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const bool pattern = ((x + y) & 1) != 0;
                source_image.setPixelColor(x, y, Palette::getColor(pattern ? 7 : 6));
                source_image.setPixelColor(x + 8, y, Palette::getColor(pattern ? 10 : 5));
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(source_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(state.screenColorMaps().size(), size_t { 1U });
        QCOMPARE(state.screenColorMaps()[0].size(), size_t { 2U });

        for (const uint8_t screen_color : state.screenColorMaps()[0]) {
            const uint8_t vmx_lo = static_cast<uint8_t>(screen_color & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>((screen_color >> 4U) & 0x0FU);
            QVERIFY(vmx_lo < vmx_hi);
        }
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0x76U });
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0xA5U });

        // Both cells share the exact same canonical checkerboard glyph, so dedup yields 1 char!
        QCOMPARE(convert_result.value().stats.finalCharCount, 1);

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), source_image.size());
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 16; ++x) {
                QCOMPARE(rendered.pixel(x, y), source_image.pixel(x, y));
            }
        }
    }

    // 2. PER_TILE: Two 2x2 tiles with identical glyph geometry but distinct screen colors.
    // Verify gated_screen_color keeps them distinct in tile_to_id dedup and renders losslessly.
    {
        QImage source_image(32, 16, QImage::Format_ARGB32);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                const bool pattern = ((x + y) & 1) != 0;
                source_image.setPixelColor(x, y, Palette::getColor(pattern ? 14 : 6));
                source_image.setPixelColor(x + 16, y, Palette::getColor(pattern ? 13 : 5));
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        options.tileSize = QSize(2, 2);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(source_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(convert_result.value().stats.finalTileCount, 2);
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0xE6U });
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0xD5U });

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 32; ++x) {
                QCOMPARE(rendered.pixel(x, y), source_image.pixel(x, y));
            }
        }
    }

    // 3. GLOBAL: Auto (canonical VmxLo < VmxHi) and Manual (manualBgColors[1]=VmxHi, [2]=VmxLo).
    {
        QImage source_image(16, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 16; ++x) {
                source_image.setPixelColor(x, y, Palette::getColor((x < 8) ? 2 : 7));
            }
        }

        vchar64::ImageConversionOptions auto_options;
        auto_options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        auto_options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        auto_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        auto_options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        const vchar64::Result<vchar64::ImageConversionOutput> auto_result = vchar64::convertImageToState(source_image, auto_options);
        QVERIFY2(auto_result.isOk(), qPrintable(auto_result.errorMessage()));
        QCOMPARE(auto_result.value().stats.resolvedBgColors[1], uint8_t { 7U }); // VmxHi
        QCOMPARE(auto_result.value().stats.resolvedBgColors[2], uint8_t { 2U }); // VmxLo
        QCOMPARE(auto_result.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR1), 7);
        QCOMPARE(auto_result.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR2), 2);

        vchar64::ImageConversionOptions manual_options = auto_options;
        manual_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        manual_options.manualBgColors = { 0U, 14U, 6U, 0U }; // VmxHi = 14, VmxLo = 6
        const vchar64::Result<vchar64::ImageConversionOutput> manual_result = vchar64::convertImageToState(source_image, manual_options);
        QVERIFY2(manual_result.isOk(), qPrintable(manual_result.errorMessage()));
        QCOMPARE(manual_result.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(manual_result.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
    }

    // 4. Dithering (None, FloydSteinberg, Bayer2x2, Bayer4x4) + ditherStrength == 0 parity.
    {
        QImage gradient_image(8, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const int intensity = 90 + (((y * 8) + x) / 2);
                gradient_image.setPixelColor(x, y, QColor(intensity, intensity, intensity));
            }
        }

        vchar64::ImageConversionOptions base_options;
        base_options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        base_options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        base_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        base_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        base_options.manualBgColors = { 0U, 1U, 0U, 0U }; // White on Black
        base_options.ditherMode = vchar64::ImageDitherMode::kNone;

        const vchar64::Result<vchar64::ImageConversionOutput> none_result = vchar64::convertImageToState(gradient_image, base_options);
        QVERIFY(none_result.isOk());

        static constexpr std::array<vchar64::ImageDitherMode, 3> kDitherModes = {
            vchar64::ImageDitherMode::kFloydSteinberg,
            vchar64::ImageDitherMode::kBayer2x2,
            vchar64::ImageDitherMode::kBayer4x4,
        };
        for (const vchar64::ImageDitherMode mode : kDitherModes) {
            vchar64::ImageConversionOptions zero_strength_options = base_options;
            zero_strength_options.ditherMode = mode;
            zero_strength_options.ditherStrength = 0;
            const vchar64::Result<vchar64::ImageConversionOutput> zero_strength_result = vchar64::convertImageToState(gradient_image, zero_strength_options);
            QVERIFY(zero_strength_result.isOk());
            AssertBuffersMatch(*zero_strength_result.value().state, *none_result.value().state);

            vchar64::ImageConversionOptions full_strength_options = base_options;
            full_strength_options.ditherMode = mode;
            full_strength_options.ditherStrength = 100;
            const vchar64::Result<vchar64::ImageConversionOutput> full_strength_result = vchar64::convertImageToState(gradient_image, full_strength_options);
            QVERIFY(full_strength_result.isOk());
            bool has_mixed = false;
            for (int row = 0; row < 8; ++row) {
                const uint8_t row_byte = full_strength_result.value().state->charset()[static_cast<size_t>(row)];
                if (row_byte != 0x00U && row_byte != 0xFFU) {
                    has_mixed = true;
                }
            }
            QVERIFY(has_mixed);
        }
    }

    // 5. preserveFullCanvasMap == true: inactive cells get (alphaMatteColor << 4) | alphaMatteColor.
    {
        QImage source_image(32, 16, QImage::Format_ARGB32);
        source_image.fill(Palette::getColor(1).rgba());
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.sourceCharRegion = QRect(1, 0, 2, 1);
        options.preserveFullCanvasMap = true;
        options.alphaMatteColor = 6U; // Blue

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(source_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.mapSize(), QSize(4, 2));
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0x66U });
        QCOMPARE(state.screenColorMaps()[0][7], uint8_t { 0x66U });

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.pixel(0, 0), Palette::getColor(6).rgba());
        QCOMPARE(rendered.pixel(31, 15), Palette::getColor(6).rgba());
        QCOMPARE(rendered.pixel(8, 0), Palette::getColor(1).rgba());
    }
}

void TestImageConverter::testBitmapMulticolorConversionFull4BitCmxLoAndDoubleWide()
{
    // 1. convertImageToState with doubleWideSourcePixels == true (160x200 -> 40x25)
    // and full 4-bit CmxLo (both < 8 without | 0x08U and >= 8 without truncation).
    {
        QImage source_image(8, 8, QImage::Format_ARGB32); // 2x1 cells in double-wide 4x8 native px
        // Cell 0: $D021=0, plus 11, 14, 15 (all >= 8 -> canonical VmxHi=11, VmxLo=14, CmxLo=15).
        // Cell 1: $D021=0, plus 1, 2, 3 (all < 8 -> canonical VmxHi=1, VmxLo=2, CmxLo=3, NO | 0x08U!).
        for (int y = 0; y < 8; ++y) {
            source_image.setPixelColor(0, y, Palette::getColor(0));
            source_image.setPixelColor(1, y, Palette::getColor(11));
            source_image.setPixelColor(2, y, Palette::getColor(14));
            source_image.setPixelColor(3, y, Palette::getColor(15));

            source_image.setPixelColor(4, y, Palette::getColor(0));
            source_image.setPixelColor(5, y, Palette::getColor(1));
            source_image.setPixelColor(6, y, Palette::getColor(2));
            source_image.setPixelColor(7, y, Palette::getColor(3));
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 0U, 0U, 0U };
        options.maxChars = 1000;

        const vchar64::Result<QImage> preview_result = vchar64::prepareSourcePreviewImage(source_image, options);
        QVERIFY(preview_result.isOk());
        QCOMPARE(preview_result.value().size(), QSize(8, 8));

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(source_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);

        // Verify canonical VmxHi <= VmxLo <= CmxLo and full 4-bit CmxLo (no | 0x08U).
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0xBEU }); // VmxHi=11(B), VmxLo=14(E)
        QCOMPARE(state.colorMap()[0], uint8_t { 15U }); // CmxLo=15
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0x12U }); // VmxHi=1, VmxLo=2
        QCOMPARE(state.colorMap()[1], uint8_t { 3U }); // CmxLo=3 (NOT 3|8=11!)

        // Both cells have identical canonical 00 01 10 11 bit patterns -> 1 deduplicated char!
        QCOMPARE(convert_result.value().stats.finalCharCount, 1);

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), QSize(16, 8));
        for (int y = 0; y < 8; ++y) {
            QCOMPARE(rendered.pixel(0, y), Palette::getColor(0).rgba());
            QCOMPARE(rendered.pixel(1, y), Palette::getColor(0).rgba());
            QCOMPARE(rendered.pixel(2, y), Palette::getColor(11).rgba());
            QCOMPARE(rendered.pixel(4, y), Palette::getColor(14).rgba());
            QCOMPARE(rendered.pixel(6, y), Palette::getColor(15).rgba());

            QCOMPARE(rendered.pixel(8, y), Palette::getColor(0).rgba());
            QCOMPARE(rendered.pixel(10, y), Palette::getColor(1).rgba());
            QCOMPARE(rendered.pixel(12, y), Palette::getColor(2).rgba());
            QCOMPARE(rendered.pixel(14, y), Palette::getColor(3).rgba());
        }
    }

    // 2. convertIndexedToState with ColorDistanceMetric::kNeighbor (must NOT trigger Text MC Koala path!).
    {
        vchar64::IndexedC64Image indexed;
        indexed.width = 8;
        indexed.height = 8;
        indexed.doubleWidePixels = true;
        indexed.pixels.assign(64U, 0U);
        for (int y = 0; y < 8; ++y) {
            indexed.pixels[static_cast<size_t>((y * 8) + 0)] = 0U;
            indexed.pixels[static_cast<size_t>((y * 8) + 1)] = 10U;
            indexed.pixels[static_cast<size_t>((y * 8) + 2)] = 12U;
            indexed.pixels[static_cast<size_t>((y * 8) + 3)] = 15U;

            indexed.pixels[static_cast<size_t>((y * 8) + 4)] = 0U;
            indexed.pixels[static_cast<size_t>((y * 8) + 5)] = 2U;
            indexed.pixels[static_cast<size_t>((y * 8) + 6)] = 4U;
            indexed.pixels[static_cast<size_t>((y * 8) + 7)] = 6U;
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        options.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0xACU }); // 10, 12
        QCOMPARE(state.colorMap()[0], uint8_t { 15U });
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0x24U }); // 2, 4
        QCOMPARE(state.colorMap()[1], uint8_t { 6U }); // Full 4-bit (< 8, no | 0x08U)
    }

    // 3. Double-wide false (320x200 display px) vs true (160x200 native px) on kFitC64Screen.
    {
        QImage base_image(32, 16, QImage::Format_ARGB32);
        base_image.fill(Palette::getColor(0).rgba());
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        options.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> double_wide_preview_result = vchar64::prepareSourcePreviewImage(base_image, options);
        QVERIFY(double_wide_preview_result.isOk());
        QCOMPARE(double_wide_preview_result.value().size(), QSize(160, 200));

        options.doubleWideSourcePixels = false;
        const vchar64::Result<QImage> display_width_preview_result = vchar64::prepareSourcePreviewImage(base_image, options);
        QVERIFY(display_width_preview_result.isOk());
        QCOMPARE(display_width_preview_result.value().size(), QSize(320, 200));
    }

    // 4. Regression check: 2-color bright cell ($D021=1 White + 15 Light Grey) must NOT
    // inject phantom Black (0) into unused triplet slots (keeps them at bg0=1).
    {
        QImage bright_cell(4, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            bright_cell.setPixelColor(0, y, Palette::getColor(1));
            bright_cell.setPixelColor(1, y, Palette::getColor(1));
            bright_cell.setPixelColor(2, y, Palette::getColor(15));
            bright_cell.setPixelColor(3, y, Palette::getColor(15));
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 1U, 0U, 0U, 0U }; // $D021 = White (1)
        options.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        options.ditherStrength = 100;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(bright_cell, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        // Unused triplet slots stay at $D021 (1), sorted -> VmxHi=1, VmxLo=1, CmxLo=15 (no phantom 0!).
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0x11U });
        QCOMPARE(state.colorMap()[0], uint8_t { 15U });
    }

    // 5. FOREGROUND_COLOR_GLOBAL (auto and manual $D021/VmxHi/VmxLo/CmxLo).
    {
        QImage source_image(4, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            source_image.setPixelColor(0, y, Palette::getColor(0));
            source_image.setPixelColor(1, y, Palette::getColor(5));
            source_image.setPixelColor(2, y, Palette::getColor(10));
            source_image.setPixelColor(3, y, Palette::getColor(14));
        }

        vchar64::ImageConversionOptions global_options;
        global_options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        global_options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        global_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        global_options.doubleWideSourcePixels = true;
        global_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        global_options.manualBgColors = { 0U, 5U, 10U, 0U };
        global_options.manualGlobalForeground = 14U;

        const vchar64::Result<vchar64::ImageConversionOutput> manual_result = vchar64::convertImageToState(source_image, global_options);
        QVERIFY2(manual_result.isOk(), qPrintable(manual_result.errorMessage()));
        const State& manual_state = *manual_result.value().state;
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 5);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 10);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);

        global_options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        const vchar64::Result<vchar64::ImageConversionOutput> auto_result = vchar64::convertImageToState(source_image, global_options);
        QVERIFY2(auto_result.isOk(), qPrintable(auto_result.errorMessage()));
        const State& auto_state = *auto_result.value().state;
        const QImage rendered = DocumentImageRenderer::renderMap(auto_state, 0, false);
        QCOMPARE(rendered.size(), QSize(8, 8));
        QCOMPARE(rendered.pixel(0, 0), Palette::getColor(0).rgba());
        QCOMPARE(rendered.pixel(2, 0), Palette::getColor(5).rgba());
        QCOMPARE(rendered.pixel(4, 0), Palette::getColor(10).rgba());
        QCOMPARE(rendered.pixel(6, 0), Palette::getColor(14).rgba());
    }

    // 6. FOREGROUND_COLOR_PER_TILE: two 2x2 tiles with identical geometry but distinct
    // screen colors verify gated_screen_color keeps them separate (finalTileCount == 2) and lossless.
    {
        static constexpr std::array<int, 4> kTile0Colors = { 0, 2, 5, 11 };
        static constexpr std::array<int, 4> kTile1Colors = { 0, 6, 10, 14 };
        QImage source_image(16, 16, QImage::Format_ARGB32); // 4x2 chars in double-wide 4x8 native px -> two 2x2 tiles
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 8; ++x) {
                const int lane = x % 4;
                source_image.setPixelColor(x, y, Palette::getColor(kTile0Colors[static_cast<size_t>(lane)]));
                source_image.setPixelColor(x + 8, y, Palette::getColor(kTile1Colors[static_cast<size_t>(lane)]));
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        options.tileSize = QSize(2, 2);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 0U, 0U, 0U };

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(source_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(convert_result.value().stats.finalTileCount, 2);
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0x25U });
        QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 0), 11);
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0x6AU });
        QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 1), 14);

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), QSize(32, 16));
        for (int y = 0; y < 16; ++y) {
            QCOMPARE(rendered.pixel(0, y), Palette::getColor(0).rgba());
            QCOMPARE(rendered.pixel(2, y), Palette::getColor(2).rgba());
            QCOMPARE(rendered.pixel(4, y), Palette::getColor(5).rgba());
            QCOMPARE(rendered.pixel(6, y), Palette::getColor(11).rgba());

            QCOMPARE(rendered.pixel(16, y), Palette::getColor(0).rgba());
            QCOMPARE(rendered.pixel(18, y), Palette::getColor(6).rgba());
            QCOMPARE(rendered.pixel(20, y), Palette::getColor(10).rgba());
            QCOMPARE(rendered.pixel(22, y), Palette::getColor(14).rgba());
        }
    }
}

void TestImageConverter::testBitmapFullScreen1000CellsForceFitAndRepoFixtures()
{
    const auto load_fixture = [](const QString& filename) -> QImage {
        const QString full_path = QStringLiteral(SOURCE_DIR "/tests/") + filename;
        QImageReader reader(full_path);
        reader.setAutoTransform(true);
        return reader.read();
    };

    // 1. Lossless full-screen 40x25 (1,000 distinct 8x8 cells) in Bitmap Hi-Res.
    {
        const QImage full_screen_image = MakeSolidBlockPatternImage(40, 25, 8, 8);
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(full_screen_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const State& state = *convert_result.value().state;
        QCOMPARE(convert_result.value().stats.finalCharCount, 1000);
        QCOMPARE(convert_result.value().stats.finalTileCount, 1000);
        QVERIFY(!convert_result.value().stats.exceededCharLimit);
        QVERIFY(!convert_result.value().stats.exceededTileLimit);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.charset().size(), size_t { 8000U });
        QCOMPARE(state.tileTable().size(), size_t { 1000U });
        QCOMPARE(state.tileTable()[999], uint16_t { 999U });

        // Force-fit down to 64 chars in Bitmap Hi-Res.
        options.maxChars = 64;
        options.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_result = vchar64::convertImageToState(full_screen_image, options);
        QVERIFY2(fit_result.isOk(), qPrintable(fit_result.errorMessage()));
        QVERIFY(!fit_result.value().stats.exceededCharLimit);
        QCOMPARE(fit_result.value().stats.finalCharCount, 64);
        QCOMPARE(fit_result.value().stats.mergedCharsCount, 936);
        QCOMPARE(DocumentImageRenderer::renderMap(*fit_result.value().state, 0, false).size(), QSize(320, 200));
    }

    static constexpr std::array<State::CharacterMode, 2> kBitmapModes = {
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
    };

    // 2. Repository fixtures (test_photo_dither_gradient.jpg & test_amiga_ocs_copper_320x200.png)
    // in both Bitmap Hi-Res and Bitmap Multicolor: lossless <= 1,000 chars and force-fit <= 256.
    for (const QString& fixture_name : {
             QStringLiteral("test_photo_dither_gradient.jpg"),
             QStringLiteral("test_amiga_ocs_copper_320x200.png"),
         }) {
        const QImage image = load_fixture(fixture_name);
        QVERIFY(!image.isNull());

        for (const State::CharacterMode mode : kBitmapModes) {
            vchar64::ImageConversionOptions options;
            options.characterMode = mode;
            options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
            options.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
            options.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
            options.ditherStrength = 80;
            options.maxChars = 1000;
            options.forceFitCharLimit = false;

            const vchar64::Result<vchar64::ImageConversionOutput> full_result = vchar64::convertImageToState(
                image, options, fixture_name);
            QVERIFY2(full_result.isOk(), qPrintable(full_result.errorMessage()));
            QVERIFY(!full_result.value().stats.exceededCharLimit);
            QVERIFY(!full_result.value().stats.exceededTileLimit);
            QVERIFY(full_result.value().stats.finalCharCount <= 1000);
            const QImage rendered = DocumentImageRenderer::renderMap(*full_result.value().state, 0, false);
            QCOMPARE(rendered.size(), QSize(320, 200));

            // Also verify opt-in forceFitCharLimit down to 256 chars works cleanly.
            options.maxChars = 256;
            options.forceFitCharLimit = true;
            const vchar64::Result<vchar64::ImageConversionOutput> fit_result = vchar64::convertImageToState(
                image, options, fixture_name);
            QVERIFY2(fit_result.isOk(), qPrintable(fit_result.errorMessage()));
            QVERIFY(!fit_result.value().stats.exceededCharLimit);
            QVERIFY(fit_result.value().stats.finalCharCount <= 256);
        }
    }

    // 3. Bitmap forceFitTileLimit (> 4,096 unique tiles) exercises RenderTilePixels()
    // in Bitmap Hi-Res and Bitmap Multicolor and verifies both overflow gating and fast fitting.
    for (const State::CharacterMode mode : kBitmapModes) {
        const bool is_bitmap_multicolor = (mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        const int cell_pixel_width = is_bitmap_multicolor ? 4 : 8;
        constexpr int kCols = 65;
        constexpr int kRows = 64; // 65 * 64 = 4,160 (> 4,096)
        QImage tile_grid(kCols * cell_pixel_width, kRows * 8, QImage::Format_ARGB32);
        tile_grid.fill(Palette::getColor(0).rgba());

        // Construct 4,160 unique (glyph_pattern, screen_color) tiles using 40 distinct
        // 1-row patterns x 105 canonical color pairs so unique_tile_count == 4,160 > 4,096.
        for (int cell_y = 0; cell_y < kRows; ++cell_y) {
            for (int cell_x = 0; cell_x < kCols; ++cell_x) {
                const int tile_index = (cell_y * kCols) + cell_x;
                const int pattern = (tile_index % 40) + 1;
                const int color_pair_index = tile_index / 40; // 0..103 (< 105 pairs for first in 1..14, second in first+1..15)
                int first_color = 1;
                int second_color = 2;
                int remaining = color_pair_index;
                for (int candidate_color = 1; candidate_color < 15; ++candidate_color) {
                    const int span = 15 - candidate_color;
                    if (remaining < span) {
                        first_color = candidate_color;
                        second_color = candidate_color + 1 + remaining;
                        break;
                    }
                    remaining -= span;
                }
                const QRgb first_rgb = Palette::getColor(first_color).rgba();
                const QRgb second_rgb = Palette::getColor(second_color).rgba();
                for (int local_y = 0; local_y < 8; ++local_y) {
                    QRgb* const line = static_cast<QRgb*>(static_cast<void*>(tile_grid.scanLine((cell_y * 8) + local_y)));
                    for (int local_x = 0; local_x < cell_pixel_width; ++local_x) {
                        const bool use_second_color = (local_y == 0)
                            ? (((pattern >> local_x) & 1) != 0)
                            : ((local_y == 1) && (((pattern >> (local_x + 2)) & 1) != 0));
                        line[(cell_x * cell_pixel_width) + local_x] = use_second_color ? second_rgb : first_rgb;
                    }
                }
            }
        }

        vchar64::ImageConversionOptions tile_options;
        tile_options.characterMode = mode;
        tile_options.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        tile_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        tile_options.doubleWideSourcePixels = is_bitmap_multicolor;
        tile_options.registerMode = vchar64::RegisterSelectionMode::kManual;
        tile_options.manualBgColors = { 0U, 0U, 0U, 0U };
        tile_options.maxChars = State::kMaxBitmapChars;
        tile_options.deduplicateChars = true;
        tile_options.deduplicateTiles = true;
        tile_options.forceFitTileLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> overflow_result = vchar64::convertImageToState(tile_grid, tile_options);
        QVERIFY2(overflow_result.isOk(), qPrintable(overflow_result.errorMessage()));
        QVERIFY(overflow_result.value().stats.exceededTileLimit);
        QVERIFY(overflow_result.value().stats.uniqueTilesBeforeMerge > State::kMaxBitmapTiles);
        QCOMPARE(overflow_result.value().stats.finalTileCount, State::kMaxBitmapTiles);

        tile_options.forceFitTileLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_result = vchar64::convertImageToState(tile_grid, tile_options);
        QVERIFY2(fit_result.isOk(), qPrintable(fit_result.errorMessage()));
        QVERIFY(!fit_result.value().stats.exceededTileLimit);
        QVERIFY(fit_result.value().stats.finalTileCount <= State::kMaxBitmapTiles);
        QVERIFY(fit_result.value().stats.mergedTilesCount > 0);
        const QImage rendered = DocumentImageRenderer::renderMap(*fit_result.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(kCols * 8, kRows * 8));
    }
}

void TestImageConverter::testRejectPerCharDefAndBlendOddIndexedColumns()
{
    // 1. FOREGROUND_COLOR_PER_CHAR_DEF is rejected cleanly by both RGB and indexed entrypoints.
    {
        QImage source_image(8, 8, QImage::Format_ARGB32);
        source_image.fill(Palette::getColor(0).rgba());

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;

        const vchar64::Result<vchar64::ImageConversionOutput> rgb_result = vchar64::convertImageToState(source_image, options);
        QVERIFY(!rgb_result.isOk());
        QCOMPARE(rgb_result.error().code, vchar64::ErrorCode::UnsupportedFormat);

        vchar64::IndexedC64Image indexed;
        indexed.width = 8;
        indexed.height = 8;
        indexed.pixels.assign(64U, 0U);
        const vchar64::Result<vchar64::ImageConversionOutput> indexed_result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY(!indexed_result.isOk());
        QCOMPARE(indexed_result.error().code, vchar64::ErrorCode::UnsupportedFormat);
    }

    // 2. Non-double-wide indexed Multicolor conversion must blend (c0, c1) pairs instead of dropping odd columns.
    {
        vchar64::IndexedC64Image indexed;
        indexed.width = 8;
        indexed.height = 8;
        indexed.pixels.resize(64U, 0U);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                // Even columns are Black (0), odd columns are White (1) -> average is mid-grey (~12), never Black (0).
                indexed.pixels[static_cast<size_t>((y * 8) + x)] = ((x & 1) != 0) ? 1U : 0U;
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = false;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 12U, 15U, 0U }; // Black, Medium Grey, Light Grey
        options.manualGlobalForeground = 1U; // White

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));

        // If odd columns were dropped (keeping only c0 == 0), every glyph byte would be 0x00.
        const State& state = *convert_result.value().state;
        const bool all_black = std::all_of(
            state.charset().begin(),
            state.charset().begin() + 8,
            [](uint8_t byte) { return byte == 0x00U; });
        QVERIFY2(!all_black, "Odd-column white pixels must contribute to downsampled Multicolor pairs");
    }
}

void TestImageConverter::testForceFitMulticolorCrossPaletteAndPerCharTileMerge()
{
    // 1. Text Multicolor forceFitCharLimit: symmetric cross-palette error prevents
    //    merging an all-pen-11 Black glyph with an all-pen-00 Black/White-FG glyph at zero cost.
    {
        QImage image(12, 8, QImage::Format_ARGB32); // 3 double-wide 4x8 cells
        // Cell 0 (weight 1): solid Black (pen 00), with White FG elsewhere? Use 3 cells:
        // Cell 0: all Red ($D022=2) except 1 White (pen 11, fg=1) pixel -> mostly pen 01
        // Cell 1: all Black ($D021=0) + 1 pixel White (fg=1) -> pen 00 almost everywhere, rep_fg=1
        // Cell 2: all Red ($D022=2) -> pen 01 everywhere (closest to Cell 0 by 1 pixel!)
        // Verify forceFitCharLimit = true with maxChars = 2 cleanly produces 2 chars with no crash/NaN.
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 4; ++x) {
                image.setPixelColor(x, y, (x == 0 && y == 0) ? Palette::getColor(1) : Palette::getColor(2));
                image.setPixelColor(4 + x, y, (x == 0 && y == 0) ? Palette::getColor(1) : Palette::getColor(0));
                image.setPixelColor(8 + x, y, Palette::getColor(2));
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.doubleWideSourcePixels = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 2U, 5U, 0U }; // Black, Red, Green
        options.deduplicateChars = true;
        options.forceFitCharLimit = true;
        options.maxChars = 2;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        QCOMPARE(convert_result.value().stats.finalCharCount, 2);
        // Cell 0 and Cell 2 (differing by 1 pixel) must merge together rather than Cell 1 merging with Cell 0/2.
        const State& state = *convert_result.value().state;
        QCOMPARE(state.getTileCharIndex(static_cast<int>(state.map()[0]), 0, 0),
            state.getTileCharIndex(static_cast<int>(state.map()[2]), 0, 0));
        QVERIFY(state.getTileCharIndex(static_cast<int>(state.map()[1]), 0, 0)
            != state.getTileCharIndex(static_cast<int>(state.map()[2]), 0, 0));
    }

    // 2. FOREGROUND_COLOR_PER_CHAR forceFitTileLimit: color-agnostic tile merging pairs
    //    nearly identical shapes even when their first-seen cell colors differ.
    {
        // Build 32 x 33 = 1,056 unique 2x1 Hi-Res tiles using only 65 unique sub-cell
        // glyphs (32 left + 33 right << 256 char limit) so Pass 3 performs zero char
        // merges and Pass 4 (MergeTilesToBudget) MUST merge 32 tiles down to 1,024.
        // Left glyphs 0 and 1 differ by exactly 1 pixel while painted in different colors
        // (White vs Yellow); all other distinct glyph pairs differ by >= 4 pixels.
        constexpr int kTileCols = 32;
        constexpr int kTileRows = 33; // 1,056 unique 2x1 tiles (> 1,024 Text tile cap).
        QImage grid_image(kTileCols * 16, kTileRows * 8, QImage::Format_ARGB32);
        grid_image.fill(Palette::getColor(0).rgba());
        for (int tile_y = 0; tile_y < kTileRows; ++tile_y) {
            for (int tile_x = 0; tile_x < kTileCols; ++tile_x) {
                const int color_index = (tile_x == 0)
                    ? 1 // White
                    : ((tile_x == 1) ? 7 : (1 + ((tile_x + tile_y) % 15))); // Yellow vs varied
                const QColor foreground_color = Palette::getColor(color_index);
                const int origin_x = tile_x * 16;
                const int origin_y = tile_y * 8;

                // Left sub-cell (0,0): sentinel at (0,7).
                grid_image.setPixelColor(origin_x, origin_y + 7, foreground_color);
                if (tile_x == 1) {
                    // Differs from tile_x == 0 by exactly 1 pixel at (1,0).
                    grid_image.setPixelColor(origin_x + 1, origin_y, foreground_color);
                } else if (tile_x >= 2) {
                    for (int bit = 0; bit < 5; ++bit) {
                        if (((tile_x >> bit) & 1) != 0) {
                            for (int px = 2; px < 6; ++px) {
                                grid_image.setPixelColor(origin_x + px, origin_y + 1 + bit, foreground_color);
                            }
                        }
                    }
                }

                // Right sub-cell (1,0): sentinel at (15,7) + 4-pixel-per-bit code for tile_y (0..32).
                grid_image.setPixelColor(origin_x + 15, origin_y + 7, foreground_color);
                for (int bit = 0; bit < 6; ++bit) {
                    if (((tile_y >> bit) & 1) != 0) {
                        for (int px = 2; px < 6; ++px) {
                            grid_image.setPixelColor(origin_x + 8 + px, origin_y + bit, foreground_color);
                        }
                    }
                }
            }
        }

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        options.tileSize = QSize(2, 1);
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 0U, 0U, 0U };
        options.deduplicateChars = true;
        options.deduplicateTiles = true;
        options.forceFitCharLimit = true;
        options.forceFitTileLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> convert_result = vchar64::convertImageToState(grid_image, options);
        QVERIFY2(convert_result.isOk(), qPrintable(convert_result.errorMessage()));
        const vchar64::ImageConversionStats& stats = convert_result.value().stats;
        QCOMPARE(stats.mergedCharsCount, 0);
        QCOMPARE(stats.finalCharCount, 65);
        QCOMPARE(stats.uniqueTilesBeforeMerge, kTileCols * kTileRows);
        QVERIFY(stats.uniqueTilesBeforeMerge > State::kMaxArbitraryTiles);
        QCOMPARE(stats.mergedTilesCount, (kTileCols * kTileRows) - State::kMaxArbitraryTiles);
        QVERIFY(stats.mergedTilesCount > 0);
        QVERIFY(!stats.exceededTileLimit);
        QCOMPARE(stats.finalTileCount, State::kMaxArbitraryTiles);

        // All 32 merges must pair the 1-pixel-apart cross-color (tile_x == 0 vs tile_x == 1)
        // tiles rather than same-color >=4-pixel-apart tiles.
        const State& state = *convert_result.value().state;
        int merged_cross_color_pairs = 0;
        for (int tile_y = 0; tile_y < kTileRows; ++tile_y) {
            if (state.getTileIndexFromMap(QPoint(0, tile_y)) == state.getTileIndexFromMap(QPoint(1, tile_y))) {
                ++merged_cross_color_pairs;
            }
        }
        QCOMPARE(merged_cross_color_pairs, (kTileCols * kTileRows) - State::kMaxArbitraryTiles);
    }
}

void TestImageConverter::testPetsciiBundledRomsMetricsAndCrop()
{
    // Exact C64 chargen ROM bitmaps:
    // - Uppercase 'A': glyph 0x01 in c64-chargen-uppercase.bin, glyph 0x41 in c64-chargen-lowercase.bin.
    // - Lowercase 'a': glyph 0x01 in c64-chargen-lowercase.bin.
    static constexpr std::array<uint8_t, 8> kGlyphUpperA = { 0x18U, 0x3CU, 0x66U, 0x7EU, 0x66U, 0x66U, 0x66U, 0x00U };
    static constexpr std::array<uint8_t, 8> kGlyphLowerA = { 0x00U, 0x00U, 0x3CU, 0x06U, 0x3EU, 0x66U, 0x3EU, 0x00U };

    const auto stamp_glyph = [](QImage& target, int cell_x, int cell_y, const std::array<uint8_t, 8>& rows, int bg, int fg) {
        const QColor bg_color = Palette::getColor(bg);
        const QColor fg_color = Palette::getColor(fg);
        for (int local_y = 0; local_y < 8; ++local_y) {
            const uint8_t row_bits = rows[static_cast<size_t>(local_y)];
            for (int local_x = 0; local_x < 8; ++local_x) {
                const bool is_set = (row_bits & (0x80U >> static_cast<unsigned int>(local_x))) != 0U;
                target.setPixelColor((cell_x * 8) + local_x, (cell_y * 8) + local_y, is_set ? fg_color : bg_color);
            }
        }
    };

    // 1. Headless PETSCII conversion using bundled Uppercase AND Lowercase ROMs
    //    (empty customFixedCharset proves vchar64_core links and registers :/res/c64-chargen-*.bin).
    QImage sample(16, 8, QImage::Format_ARGB32);
    stamp_glyph(sample, 0, 0, kGlyphUpperA, 6, 7); // Yellow 'A' on Blue
    stamp_glyph(sample, 1, 0, kGlyphLowerA, 6, 5); // Green 'a' on Blue

    vchar64::ImageConversionOptions uppercase_options;
    uppercase_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    uppercase_options.petsciiMode = true;
    uppercase_options.petsciiLowercase = false;
    uppercase_options.registerMode = vchar64::RegisterSelectionMode::kManual;
    uppercase_options.manualBgColors[0] = 6U;
    QVERIFY(uppercase_options.customFixedCharset.empty());

    const vchar64::Result<vchar64::ImageConversionOutput> uppercase_result = vchar64::convertImageToState(
        sample, uppercase_options);
    QVERIFY2(uppercase_result.isOk(), qPrintable(uppercase_result.errorMessage()));
    const State& uppercase_state = *uppercase_result.value().state;
    QCOMPARE(uppercase_state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(uppercase_state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(uppercase_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
    QCOMPARE(uppercase_state.mapSize(), QSize(2, 1));
    QCOMPARE(uppercase_state.getTileIndexFromMap(QPoint(0, 0)), 0x01);
    QCOMPARE(uppercase_state.getColorFromMap(QPoint(0, 0)), 7);

    vchar64::ImageConversionOptions lowercase_options = uppercase_options;
    lowercase_options.petsciiLowercase = true;
    const vchar64::Result<vchar64::ImageConversionOutput> lowercase_result = vchar64::convertImageToState(
        sample, lowercase_options);
    QVERIFY2(lowercase_result.isOk(), qPrintable(lowercase_result.errorMessage()));
    const State& lowercase_state = *lowercase_result.value().state;
    QCOMPARE(lowercase_state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(lowercase_state.mapSize(), QSize(2, 1));
    QCOMPARE(lowercase_state.getTileIndexFromMap(QPoint(0, 0)), 0x41);
    QCOMPARE(lowercase_state.getColorFromMap(QPoint(0, 0)), 7);
    QCOMPARE(lowercase_state.getTileIndexFromMap(QPoint(1, 0)), 0x01);
    QCOMPARE(lowercase_state.getColorFromMap(QPoint(1, 0)), 5);
    QVERIFY(uppercase_state.charset() != lowercase_state.charset());

    // 2. PETSCII with ColorDistanceMetric::kNeighbor and kPaletteCycle must not bypass
    //    the PETSCII ROM converter even when characterMode is Multicolor.
    for (const vchar64::ColorDistanceMetric metric : {
             vchar64::ColorDistanceMetric::kNeighbor,
             vchar64::ColorDistanceMetric::kPaletteCycle,
         }) {
        vchar64::ImageConversionOptions metric_options = uppercase_options;
        metric_options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        metric_options.colorMetric = metric;
        const vchar64::Result<vchar64::ImageConversionOutput> metric_result = vchar64::convertImageToState(
            sample, metric_options);
        QVERIFY2(metric_result.isOk(), qPrintable(metric_result.errorMessage()));
        const State& metric_state = *metric_result.value().state;
        QCOMPARE(metric_state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(metric_state.getTileIndexFromMap(QPoint(0, 0)), 0x01);
        QCOMPARE(metric_state.getColorFromMap(QPoint(0, 0)), 7);
        QCOMPARE(metric_state.charset(), uppercase_state.charset());
    }

    // 3. PETSCII with sourceCharRegion crops both the auto-background histogram and
    //    the output map dimensions/content strictly to the intersected region.
    {
        QImage padded(32, 24, QImage::Format_ARGB32); // 4x3 chars
        padded.fill(Palette::getColor(2)); // Dominant Red (640 px) outside crop
        stamp_glyph(padded, 1, 1, kGlyphUpperA, 6, 7); // Yellow 'A' on Blue inside crop
        stamp_glyph(padded, 2, 1, kGlyphLowerA, 6, 13); // Light Green 'a' on Blue inside crop

        vchar64::ImageConversionOptions crop_options;
        crop_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        crop_options.petsciiMode = true;
        crop_options.petsciiLowercase = true;
        crop_options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        crop_options.sourceCharRegion = QRect(1, 1, 2, 1);

        const vchar64::Result<vchar64::ImageConversionOutput> crop_result = vchar64::convertImageToState(
            padded, crop_options);
        QVERIFY2(crop_result.isOk(), qPrintable(crop_result.errorMessage()));
        const State& crop_state = *crop_result.value().state;
        QCOMPARE(crop_result.value().stats.mapSizeChars, QSize(2, 1));
        QCOMPARE(crop_result.value().stats.mapSizeTiles, QSize(2, 1));
        QCOMPARE(crop_state.mapSize(), QSize(2, 1));
        QCOMPARE(crop_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6); // Blue inside crop, not outer Red
        QCOMPARE(crop_state.getTileIndexFromMap(QPoint(0, 0)), 0x41);
        QCOMPARE(crop_state.getColorFromMap(QPoint(0, 0)), 7);
        QCOMPARE(crop_state.getTileIndexFromMap(QPoint(1, 0)), 0x01);
        QCOMPARE(crop_state.getColorFromMap(QPoint(1, 0)), 13);

        // Completely out-of-bounds sourceCharRegion fails cleanly.
        vchar64::ImageConversionOptions out_of_bounds_options = crop_options;
        out_of_bounds_options.sourceCharRegion = QRect(10, 10, 2, 2);
        const vchar64::Result<vchar64::ImageConversionOutput> oob_result = vchar64::convertImageToState(
            padded, out_of_bounds_options);
        QVERIFY(!oob_result.isOk());
        QCOMPARE(oob_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
}

void TestImageConverter::testPetsciiBlankCellsMapToSpaceNotAtSign()
{
    // Solid-background image plus one contrasting foreground cell: blank cells
    // MUST map to C64 Space (0x20), never '@' (0x00), with fg != bg.
    for (const uint8_t bg_index : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 6U } }) {
        QImage image(24, 8, QImage::Format_ARGB32); // 3x1 cells
        image.fill(Palette::getColor(static_cast<int>(bg_index)));

        // Paint middle cell (1, 0) solid with contrasting color to ensure non-blank cells still match.
        const uint8_t contrast_color = (bg_index == 7U) ? uint8_t { 2U } : uint8_t { 7U };
        const QRgb contrast_rgb = Palette::getColor(static_cast<int>(contrast_color)).rgb();
        for (int y = 0; y < 8; ++y) {
            for (int x = 8; x < 16; ++x) {
                image.setPixel(x, y, contrast_rgb);
            }
        }

        vchar64::ImageConversionOptions options;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.petsciiMode = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors[0] = bg_index;

        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertImageToState(image, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const State& state = *result.value().state;
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), static_cast<int>(bg_index));

        // Blank cells (0, 0) and (2, 0) must be Space (0x20), never '@' (0x00), with fg != bg.
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x20);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 0x20);
        QVERIFY(state.getColorFromMap(QPoint(0, 0)) != static_cast<int>(bg_index));
        QVERIFY(state.getColorFromMap(QPoint(2, 0)) != static_cast<int>(bg_index));

        // Middle contrasting cell (1, 0) must pick a solid glyph (0xA0 inverted space) in contrast_color.
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 0xA0);
        QCOMPARE(state.getColorFromMap(QPoint(1, 0)), static_cast<int>(contrast_color));
    }
}

void TestImageConverter::testComputeTargetCanvasAndIndexedDimensionOverflowGuards()
{
    // 1. Custom char canvas at INT_MAX must fail closed via int64_t bounds checks without UB.
    {
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(Qt::black);
        vchar64::ImageConversionOptions options;
        options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        options.customCharSize = QSize(std::numeric_limits<int>::max(), std::numeric_limits<int>::max());
        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertImageToState(image, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 2. Invalid ImageScaleMode enumerator fails closed cleanly.
    {
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(Qt::black);
        vchar64::ImageConversionOptions options;
        options.scaleMode = static_cast<vchar64::ImageScaleMode>(99);
        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertImageToState(image, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // 3. Indexed image exceeding kMaxOutputCharsPerAxis (odd pixel width testing ceiling div)
    //    fails closed with InvalidDimensions.
    {
        vchar64::IndexedC64Image indexed;
        indexed.width = (vchar64::kMaxOutputCharsPerAxis * 8) + 1;
        indexed.height = 1;
        indexed.pixels.assign(static_cast<size_t>(indexed.width), uint8_t { 0U });
        vchar64::ImageConversionOptions options;
        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
}

void TestImageConverter::testPonytailAuditAlphaPreScaleNoHaloAndOriginal()
{
    // Verify premultiplied-alpha downscale-before-matte suppresses hidden-RGB
    // fringes at odd (fractional) seam boundaries AND blends semi-transparent
    // pixels onto a contrasting matte color on both Indexed8 and ARGB32 sources,
    // plus verify ImageScaleMode::kOriginal composites straight alpha in place.
    const QColor matte_color = Palette::getColor(6); // C64 Blue
    const QColor white_color(255, 255, 255);

    QImage indexed(32, 32, QImage::Format_Indexed8);
    indexed.setColorCount(4);
    indexed.setColor(0, qRgba(255, 0, 255, 0)); // Transparent magenta (hidden RGB must not bleed)
    indexed.setColor(1, qRgba(0, 0, 0, 0)); // Transparent black
    indexed.setColor(2, qRgba(255, 255, 255, 255)); // Opaque white
    indexed.setColor(3, qRgba(255, 255, 255, 128)); // Half-transparent white
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            // Odd boundary at x == 15 forces destination x == 7 to mix (x=14 transparent, x=15 opaque)
            // when downscaling 32x32 -> 16x16. Bottom half uses alpha=128 on x < 15.
            if (x < 15) {
                indexed.setPixel(x, y, (y < 16) ? ((x < 8) ? 1 : 0) : 3);
            } else {
                indexed.setPixel(x, y, 2);
            }
        }
    }

    const QImage argb_source = indexed.convertToFormat(QImage::Format_ARGB32);
    const std::array<QImage, 2> sources = { indexed, argb_source };

    for (const QImage& source : sources) {
        for (const bool smooth : { true, false }) {
            vchar64::ImageConversionOptions options;
            options.characterMode = State::CHARACTER_MODE_HIRES;
            options.scaleMode = vchar64::ImageScaleMode::kCustomChars;
            options.customCharSize = QSize(2, 2); // 16x16 output
            options.smoothScaling = smooth;
            options.alphaMatteColor = 6U; // Blue matte
            const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(source, options);
            QVERIFY(preview.isOk());
            QCOMPARE(preview.value().size(), QSize(16, 16));

            // Fully transparent region (top-left) matches matte color exactly.
            QCOMPARE(preview.value().pixelColor(2, 2), matte_color);
            // Opaque white region (right) stays pure white.
            QCOMPARE(preview.value().pixelColor(12, 2), white_color);
            // Semi-transparent region (bottom-left, alpha=128 white over blue matte)
            // blends halfway between white and blue (neither pure white nor pure blue).
            const QColor semi_pixel = preview.value().pixelColor(2, 12);
            const int expected_r = (255 * 128 + matte_color.red() * 127 + 127) / 255;
            const int expected_g = (255 * 128 + matte_color.green() * 127 + 127) / 255;
            const int expected_b = (255 * 128 + matte_color.blue() * 127 + 127) / 255;
            QVERIFY(std::abs(semi_pixel.red() - expected_r) <= 2);
            QVERIFY(std::abs(semi_pixel.green() - expected_g) <= 2);
            QVERIFY(std::abs(semi_pixel.blue() - expected_b) <= 2);

            if (smooth) {
                // Seam column x == 7 mixes transparent magenta (255,0,255,0) with opaque
                // white (255,255,255,255) over blue matte. Zero magenta bleed means red
                // never exceeds green by more than the matte's own (R - G) bias.
                const QColor seam_pixel = preview.value().pixelColor(7, 2);
                const int matte_rg_bias = std::max(0, matte_color.red() - matte_color.green());
                QVERIFY2(
                    seam_pixel.red() - seam_pixel.green() <= matte_rg_bias + 2,
                    qPrintable(QStringLiteral("Unexpected magenta halo at seam: (%1,%2,%3)")
                            .arg(seam_pixel.red())
                            .arg(seam_pixel.green())
                            .arg(seam_pixel.blue())));
                // Confirm seam actually mixed transparent + opaque (0 < alpha < 255).
                QVERIFY(seam_pixel.red() > matte_color.red() + 20);
                QVERIFY(seam_pixel.red() < 245);
            }
        }
    }

    // kOriginal path: composites straight alpha in place without scaling.
    {
        QImage original(16, 16, QImage::Format_ARGB32);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                if (x < 5) {
                    original.setPixel(x, y, qRgba(255, 0, 255, 0));
                } else if (x < 10) {
                    original.setPixel(x, y, qRgba(255, 255, 255, 128));
                } else {
                    original.setPixel(x, y, qRgba(255, 255, 255, 255));
                }
            }
        }
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.alphaMatteColor = 6U;
        const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(original, options);
        QVERIFY(preview.isOk());
        QCOMPARE(preview.value().size(), QSize(16, 16));
        QCOMPARE(preview.value().pixelColor(2, 2), matte_color);
        QCOMPARE(preview.value().pixelColor(12, 2), white_color);
        const QColor semi_pixel = preview.value().pixelColor(7, 2);
        const int expected_r = (255 * 128 + matte_color.red() * 127 + 127) / 255;
        const int expected_g = (255 * 128 + matte_color.green() * 127 + 127) / 255;
        const int expected_b = (255 * 128 + matte_color.blue() * 127 + 127) / 255;
        QVERIFY(std::abs(semi_pixel.red() - expected_r) <= 1);
        QVERIFY(std::abs(semi_pixel.green() - expected_g) <= 1);
        QVERIFY(std::abs(semi_pixel.blue() - expected_b) <= 1);
    }
}

void TestImageConverter::testWave3PetsciiPreserveFullCanvasInvertedCropAndSpeed()
{
    // Build a 4x3-char (32x24 px) synthetic image on black background (0) with a
    // solid white block (color 1) inside cells (1,1)..(3,1) and solid red (color 2) at (0,0).
    QImage source(32, 24, QImage::Format_ARGB32);
    source.fill(Palette::getColor(0));
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            source.setPixelColor(x, y, Palette::getColor(2));
        }
    }
    for (int y = 8; y < 16; ++y) {
        for (int x = 8; x < 32; ++x) {
            source.setPixelColor(x, y, Palette::getColor(1));
        }
    }

    // 1. #29: Inverted crop QRect + preserveFullCanvasMap + manualBgColors[1..3] in PETSCII mode.
    {
        vchar64::ImageConversionOptions options;
        options.petsciiMode = true;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors = { 0U, 5U, 7U, 11U };
        // Inverted QRect (negative width -2 from x=3 -> Qt normalizes to QRect(1, 1, 2, 1), cols 1..2, row 1).
        options.sourceCharRegion = QRect(3, 1, -2, 1);
        options.preserveFullCanvasMap = true;

        const vchar64::Result<vchar64::ImageConversionOutput> out = vchar64::convertImageToState(source, options);
        QVERIFY2(out.isOk(), qPrintable(out.isOk() ? QString() : out.error().detail));
        QCOMPARE(out.value().state->getMapSize(), QSize(4, 3));
        QCOMPARE(out.value().stats.resolvedBgColors[0], uint8_t { 0U });
        QCOMPARE(out.value().stats.resolvedBgColors[1], uint8_t { 5U });
        QCOMPARE(out.value().stats.resolvedBgColors[2], uint8_t { 7U });
        QCOMPARE(out.value().stats.resolvedBgColors[3], uint8_t { 11U });
        // Outside crop (0, 0) stays blank space (0x20), inside crop (1, 1)..(2, 1) matches solid block ($A0) in white (1).
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(0, 0)), 0x20);
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(1, 1)), 0xA0);
        QCOMPARE(out.value().state->getColorFromMap(QPoint(1, 1)), 1);
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(2, 1)), 0xA0);
        QCOMPARE(out.value().state->getColorFromMap(QPoint(2, 1)), 1);
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(3, 1)), 0x20);
    }

    // 2. #29: Inverted crop QRect in standard Hi-Res mode normalizes cleanly instead of falling back to full canvas.
    {
        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.sourceCharRegion = QRect(3, 1, -2, 1);
        options.preserveFullCanvasMap = false;
        const vchar64::Result<vchar64::ImageConversionOutput> out = vchar64::convertImageToState(source, options);
        QVERIFY2(out.isOk(), qPrintable(out.isOk() ? QString() : out.error().detail));
        QCOMPARE(out.value().state->getMapSize(), QSize(2, 1));
    }

    // 3. #30: Optimized PETSCII nibble-LUT + branch-and-bound matcher produces exact glyph matches.
    {
        std::vector<uint8_t> custom_rom(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        // Glyph 0x20 = blank, glyph 0x05 = diagonal stripe, glyph 0x77 = checkerboard.
        for (size_t row = 0U; row < 8U; ++row) {
            custom_rom[0x05U * 8U + row] = static_cast<uint8_t>(0x80U >> row);
            custom_rom[0x77U * 8U + row] = (row % 2U == 0U) ? uint8_t { 0xAAU } : uint8_t { 0x55U };
        }
        QImage synthetic(16, 8, QImage::Format_ARGB32);
        synthetic.fill(Palette::getColor(0));
        for (int row = 0; row < 8; ++row) {
            synthetic.setPixelColor(row, row, Palette::getColor(14)); // matches glyph 0x05 in color 14
            for (int col = 0; col < 8; ++col) {
                if (((row + col) % 2) == 0) {
                    synthetic.setPixelColor(8 + col, row, Palette::getColor(5)); // matches glyph 0x77 in color 5
                }
            }
        }
        vchar64::ImageConversionOptions options;
        options.petsciiMode = true;
        options.customFixedCharset = custom_rom;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors[0] = 0U;
        const vchar64::Result<vchar64::ImageConversionOutput> out = vchar64::convertImageToState(synthetic, options);
        QVERIFY2(out.isOk(), qPrintable(out.isOk() ? QString() : out.error().detail));
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(0, 0)), 0x05);
        QCOMPARE(out.value().state->getColorFromMap(QPoint(0, 0)), 14);
        QCOMPARE(out.value().state->getTileIndexFromMap(QPoint(1, 0)), 0x77);
        QCOMPARE(out.value().state->getColorFromMap(QPoint(1, 0)), 5);
    }
}

void TestImageConverter::testWave4IndexedDoubleWideAndPetsciiRejection()
{
    // 1. [054] 160x200 Koala-like double-wide indexed source maps 1:1 to a 40x25
    //    Hi-Res screen with horizontally doubled pixels (col 0 -> bits 7 & 6).
    {
        vchar64::IndexedC64Image indexed;
        indexed.width = 160;
        indexed.height = 200;
        indexed.doubleWidePixels = true;
        indexed.pixels.assign(static_cast<size_t>(160 * 200), uint8_t { 0U });
        // Set source pixel (0, 0) = White (1), leaving (1..3, 0) = Black (0).
        indexed.pixels[0] = 1U;

        vchar64::ImageConversionOptions options;
        options.characterMode = State::CHARACTER_MODE_HIRES;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors[0] = 0U;

        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const State& state = *result.value().state;
        QCOMPARE(state.getMapSize(), QSize(40, 25));
        const int tile0 = state.getTileIndexFromMap(QPoint(0, 0));
        const int char0 = state.getTileCharIndex(tile0, 0, 0);
        QVERIFY(char0 >= 0);
        // Doubled pixel at col 0 sets top-left 2 bits (0b11000000 = 0xC0).
        QCOMPARE(state.charset()[static_cast<size_t>(char0) * 8U], uint8_t { 0xC0U });
    }

    // 2. [054] convertIndexedToState() rejects petsciiMode with UnsupportedFormat.
    {
        vchar64::IndexedC64Image indexed;
        indexed.width = 8;
        indexed.height = 8;
        indexed.pixels.assign(64U, uint8_t { 0U });
        vchar64::ImageConversionOptions options;
        options.petsciiMode = true;
        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertIndexedToState(indexed, options);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::UnsupportedFormat);
    }
}

void TestImageConverter::testPetsciiSolidBackgroundCellsKeepBlankSlotAndDefaultFg()
{
    // 1. Bundled C64 ROM: solid-background cells keep `blank_slot == 0x20` and exact
    //    `default_blank_fg` (`0` when `bg == 1`, `1` otherwise), even when `bg > 1`
    //    (where evaluating `fg == 0` would otherwise tie-break and overwrite `best_fg`).
    for (const uint8_t bg_index : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 6U }, uint8_t { 14U } }) {
        QImage image(16, 8, QImage::Format_ARGB32);
        image.fill(Palette::getColor(static_cast<int>(bg_index)));

        vchar64::ImageConversionOptions options;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.petsciiMode = true;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors[0] = bg_index;

        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertImageToState(image, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const State& state = *result.value().state;
        const int expected_blank_fg = (bg_index == 1U) ? 0 : 1;
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x20);
        QCOMPARE(state.getColorFromMap(QPoint(0, 0)), expected_blank_fg);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 0x20);
        QCOMPARE(state.getColorFromMap(QPoint(1, 0)), expected_blank_fg);
    }

    // 2. Custom ROM with BOTH glyph 0x00 and glyph 0x20 all-zero: solid-background cell
    //    must keep preferred `blank_slot = 0x20` and `default_blank_fg = 1` instead of
    //    overwriting with lower-index blank glyph `0x00` or `fg = 0`, while non-blank cells
    //    still match exact glyphs.
    {
        std::vector<uint8_t> custom_rom(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        for (size_t row = 0U; row < 8U; ++row) {
            custom_rom[0x05U * 8U + row] = static_cast<uint8_t>(0x80U >> row);
        }
        QImage image(16, 8, QImage::Format_ARGB32);
        image.fill(Palette::getColor(6)); // Blue background
        for (int row = 0; row < 8; ++row) {
            image.setPixelColor(8 + row, row, Palette::getColor(7)); // Yellow diagonal in cell (1, 0)
        }

        vchar64::ImageConversionOptions options;
        options.scaleMode = vchar64::ImageScaleMode::kOriginal;
        options.petsciiMode = true;
        options.customFixedCharset = custom_rom;
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
        options.manualBgColors[0] = 6U;

        const vchar64::Result<vchar64::ImageConversionOutput> result = vchar64::convertImageToState(image, options);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        const State& state = *result.value().state;
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x20);
        QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 0x05);
        QCOMPARE(state.getColorFromMap(QPoint(1, 0)), 7);
    }
}

QTEST_GUILESS_MAIN(TestImageConverter)

#include "tst_imageconverter.moc"
