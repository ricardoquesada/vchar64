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
#include <vector>

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QPoint>
#include <QRect>
#include <QRgb>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include "core/documentimagerenderer.h"
#include "core/imageconverter.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"

namespace {

// Builds a synthetic 10,002- or 10,003-byte Koala Painter PRG payload in memory.
[[nodiscard]] QByteArray BuildSyntheticKoalaPayload(
    const std::array<uint8_t, 8000>& bitmap,
    const std::array<uint8_t, 1000>& screen_ram,
    const std::array<uint8_t, 1000>& color_ram,
    uint8_t bg_color,
    bool include_bg_byte)
{
    QByteArray payload;
    payload.reserve(include_bg_byte ? 10003 : 10002);
    payload.append('\x00');
    payload.append('\x60');
    payload.append(reinterpret_cast<const char*>(bitmap.data()), static_cast<qsizetype>(bitmap.size()));
    payload.append(reinterpret_cast<const char*>(screen_ram.data()), static_cast<qsizetype>(screen_ram.size()));
    payload.append(reinterpret_cast<const char*>(color_ram.data()), static_cast<qsizetype>(color_ram.size()));
    if (include_bg_byte) {
        payload.append(static_cast<char>(bg_color));
    }
    return payload;
}

// Generates a deterministic grid of distinct `chars_w x chars_h` blocks for budget tests.
[[nodiscard]] QImage MakeSolidBlockPatternImage(
    int chars_w,
    int chars_h,
    int cell_px_w,
    int cell_px_h)
{
    QImage image(chars_w * cell_px_w, chars_h * cell_px_h, QImage::Format_ARGB32);
    image.fill(Palette::getColor(0).rgba());
    for (int cy = 0; cy < chars_h; ++cy) {
        for (int cx = 0; cx < chars_w; ++cx) {
            const uint32_t seed = static_cast<uint32_t>((cy * chars_w) + cx + 1);
            const QRgb fg = Palette::getColor(1 + static_cast<int>(seed % 15U)).rgba();
            for (int ly = 0; ly < cell_px_h; ++ly) {
                QRgb* const line = static_cast<QRgb*>(static_cast<void*>(image.scanLine((cy * cell_px_h) + ly)));
                for (int lx = 0; lx < cell_px_w; ++lx) {
                    bool is_fg = false;
                    if (ly < 2) {
                        const int bit_pos = (ly * cell_px_w) + lx;
                        is_fg = ((seed >> static_cast<unsigned int>(bit_pos)) & 0x01U) != 0U;
                    } else if (ly == 2 && lx == 0) {
                        is_fg = true; // Guarantee non-zero distinctness from all-zero blank glyph.
                    }
                    if (is_fg) {
                        line[(cx * cell_px_w) + lx] = fg;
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
    vchar64::ImageConversionOptions opts;

    const vchar64::Result<vchar64::ImageConversionOutput> null_convert = vchar64::convertImageToState(QImage(), opts);
    QVERIFY(!null_convert.isOk());
    QCOMPARE(null_convert.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!null_convert.errorMessage().isEmpty());

    const vchar64::Result<QImage> null_preview = vchar64::prepareSourcePreviewImage(QImage(), opts);
    QVERIFY(!null_preview.isOk());
    QCOMPARE(null_preview.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!null_preview.errorMessage().isEmpty());

    {
        vchar64::IndexedC64Image bad_idx;
        bad_idx.width = 0;
        bad_idx.height = 10;
        const vchar64::Result<vchar64::ImageConversionOutput> r1 = vchar64::convertIndexedToState(bad_idx, opts);
        QVERIFY(!r1.isOk());
        QCOMPARE(r1.error().code, vchar64::ErrorCode::InvalidDimensions);

        const vchar64::Result<QImage> p1 = vchar64::renderIndexedPreviewImage(bad_idx);
        QVERIFY(!p1.isOk());
        QCOMPARE(p1.error().code, vchar64::ErrorCode::InvalidDimensions);

        bad_idx.width = 8;
        bad_idx.height = -1;
        bad_idx.pixels.assign(8U, 0U);
        QCOMPARE(vchar64::convertIndexedToState(bad_idx, opts).error().code, vchar64::ErrorCode::InvalidDimensions);

        bad_idx.height = 8;
        bad_idx.pixels.clear();
        QCOMPARE(vchar64::convertIndexedToState(bad_idx, opts).error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(vchar64::renderIndexedPreviewImage(bad_idx).error().code, vchar64::ErrorCode::InvalidDimensions);

        bad_idx.pixels.assign(63U, 0U);
        QCOMPARE(vchar64::convertIndexedToState(bad_idx, opts).error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(vchar64::renderIndexedPreviewImage(bad_idx).error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    QImage tiny(16, 16, QImage::Format_ARGB32);
    tiny.fill(Qt::black);

    const std::array<QSize, 4> bad_custom_sizes = {
        QSize(0, 10),
        QSize(513, 10),
        QSize(10, 513),
        QSize(200, 200),
    };
    for (const QSize& bad_size : bad_custom_sizes) {
        vchar64::ImageConversionOptions custom_opts = opts;
        custom_opts.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        custom_opts.customCharSize = bad_size;

        const vchar64::Result<QImage> prev_res = vchar64::prepareSourcePreviewImage(tiny, custom_opts);
        QVERIFY(!prev_res.isOk());
        QCOMPARE(prev_res.error().code, vchar64::ErrorCode::InvalidDimensions);

        const vchar64::Result<vchar64::ImageConversionOutput> conv_res = vchar64::convertImageToState(tiny, custom_opts);
        QVERIFY(!conv_res.isOk());
        QCOMPARE(conv_res.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    QImage huge(4104, 16, QImage::Format_ARGB32);
    huge.fill(Qt::black);
    vchar64::ImageConversionOptions orig_opts = opts;
    orig_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
    orig_opts.characterMode = State::CHARACTER_MODE_HIRES;
    const vchar64::Result<vchar64::ImageConversionOutput> huge_res = vchar64::convertImageToState(huge, orig_opts);
    QVERIFY(!huge_res.isOk());
    QCOMPARE(huge_res.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestImageConverter::testMulticolorBit3AcrossAllForegroundModes()
{
    QImage src(16, 16, QImage::Format_ARGB32);
    src.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            if (x < 2) {
                src.setPixelColor(x, y, Palette::getColor(5));
            } else if (x < 4) {
                src.setPixelColor(x, y, Palette::getColor(7));
            } else if (x < 6) {
                src.setPixelColor(x, y, Palette::getColor(2)); // Red (< 8)
            }
        }
    }
    // Second tile area exercises candidate fg color >= 8 (10 = Light Red).
    for (int y = 8; y < 16; ++y) {
        for (int x = 8; x < 16; ++x) {
            src.setPixelColor(x, y, Palette::getColor(10));
        }
    }

    const std::array<State::ForegroundColorMode, 3> fg_modes = {
        State::FOREGROUND_COLOR_PER_CHAR,
        State::FOREGROUND_COLOR_PER_TILE,
        State::FOREGROUND_COLOR_GLOBAL,
    };
    const std::array<QSize, 2> tile_sizes = { QSize(1, 1), QSize(2, 2) };

    for (const State::ForegroundColorMode fg_mode : fg_modes) {
        for (const QSize& tile_size : tile_sizes) {
            vchar64::ImageConversionOptions opts;
            opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            opts.foregroundColorMode = fg_mode;
            opts.tileSize = tile_size;
            opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
            opts.registerMode = vchar64::RegisterSelectionMode::kManual;
            opts.manualBgColors = { 0U, 5U, 7U, 15U };
            opts.manualGlobalForeground = 2U;

            const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
            QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
            const State& state = *res.value().state;

            QVERIFY((static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
            for (int tile_idx = 0; tile_idx < state.maxTiles(); ++tile_idx) {
                QVERIFY(state.shouldBeDisplayedInMulticolor2(tile_idx));
            }
            for (const uint8_t tc : state.tileColors()) {
                QVERIFY((tc & 0x0FU) >= 8U);
            }
            for (const uint8_t cm : state.colorMap()) {
                QVERIFY((cm & 0x0FU) >= 8U);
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
    QTest::addColumn<int>("charMode");
    QTest::addColumn<int>("fgMode");
    QTest::addColumn<QSize>("tileSize");

    const std::array<std::pair<const char*, int>, 3> char_modes = { {
        { "HiRes", static_cast<int>(State::CHARACTER_MODE_HIRES) },
        { "Multicolor", static_cast<int>(State::CHARACTER_MODE_MULTICOLOR) },
        { "ExtendedColor", static_cast<int>(State::CHARACTER_MODE_EXTENDED_COLOR) },
    } };
    const std::array<std::pair<const char*, int>, 3> fg_modes = { {
        { "Global", static_cast<int>(State::FOREGROUND_COLOR_GLOBAL) },
        { "PerTile", static_cast<int>(State::FOREGROUND_COLOR_PER_TILE) },
        { "PerChar", static_cast<int>(State::FOREGROUND_COLOR_PER_CHAR) },
    } };
    const std::array<QSize, 2> tile_sizes = { QSize(1, 1), QSize(2, 2) };

    for (const auto& cm : char_modes) {
        for (const auto& fm : fg_modes) {
            for (const QSize& ts : tile_sizes) {
                const QByteArray name = QByteArray(cm.first) + "_" + QByteArray(fm.first)
                    + "_" + QByteArray::number(ts.width()) + "x" + QByteArray::number(ts.height());
                QTest::newRow(name.constData()) << cm.second << fm.second << ts;
            }
        }
    }
}

void TestImageConverter::testVicModesAndArbitraryWxHTiles()
{
    QFETCH(int, charMode);
    QFETCH(int, fgMode);
    QFETCH(QSize, tileSize);

    // 32x16 image (4x2 chars) -> two 2x2 tiles with identical geometry but different fg colors (2 vs 5).
    QImage src(32, 16, QImage::Format_ARGB32);
    src.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            if ((((x / 2) + y) & 1) != 0) {
                src.setPixelColor(x, y, Palette::getColor(2)); // Red
                src.setPixelColor(x + 16, y, Palette::getColor(5)); // Green
            }
        }
    }

    const QString doc_name = QStringLiteral("/tmp/test_sprite.png");
    vchar64::ImageConversionOptions opts;
    opts.characterMode = static_cast<State::CharacterMode>(charMode);
    opts.foregroundColorMode = static_cast<State::ForegroundColorMode>(fgMode);
    opts.tileSize = tileSize;
    opts.scaleMode = vchar64::ImageScaleMode::kOriginal;

    const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts, doc_name);
    QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

    const State& state = *res.value().state;
    QVERIFY(state.isArbitraryTileLayout());
    QCOMPARE(state.tileProperties().size, tileSize);
    QCOMPARE(state.tileProperties().interleaved, 1);
    QCOMPARE(
        state.tileTable().size(),
        static_cast<size_t>(state.maxTiles() * tileSize.width() * tileSize.height()));
    QCOMPARE(state.getLoadedFilename(), doc_name);
    QVERIFY(!state.isModified());
    QVERIFY(state.undoStack()->isClean());

    if (fgMode == static_cast<int>(State::FOREGROUND_COLOR_GLOBAL)) {
        const uint8_t expected_fg = res.value().stats.resolvedGlobalForeground;
        if (charMode == static_cast<int>(State::CHARACTER_MODE_MULTICOLOR)) {
            QVERIFY((expected_fg & 0x0FU) >= 8U);
        }
        QCOMPARE(static_cast<uint8_t>(state.getGlobalColorForPen(State::PEN_FOREGROUND)), expected_fg);
        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QVERIFY(!rendered.isNull());
    }

    if (tileSize == QSize(2, 2) && fgMode == static_cast<int>(State::FOREGROUND_COLOR_PER_CHAR)) {
        vchar64::ImageConversionOptions shared_bg_opts = opts;
        shared_bg_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        shared_bg_opts.manualBgColors = { 0U, 11U, 12U, 15U };
        const vchar64::Result<vchar64::ImageConversionOutput> per_char_res = vchar64::convertImageToState(src, shared_bg_opts, doc_name);
        QVERIFY(per_char_res.isOk());

        vchar64::ImageConversionOptions per_tile_opts = shared_bg_opts;
        per_tile_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        const vchar64::Result<vchar64::ImageConversionOutput> per_tile_res = vchar64::convertImageToState(src, per_tile_opts, doc_name);
        QVERIFY(per_tile_res.isOk());
        QVERIFY(per_char_res.value().stats.finalTileCount < per_tile_res.value().stats.finalTileCount);
    }
}

void TestImageConverter::testScaleModesAspectAndSourceFormats()
{
    QImage base(24, 16, QImage::Format_ARGB32);
    base.fill(Palette::getColor(0).rgba());
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 12; ++x) {
            base.setPixelColor(x, y, Palette::getColor(1));
        }
    }

    // kFitC64Screen dimensions in Hi-Res vs Multicolor (doubleWideSourcePixels true vs false).
    {
        vchar64::ImageConversionOptions hires_fit;
        hires_fit.characterMode = State::CHARACTER_MODE_HIRES;
        hires_fit.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        const vchar64::Result<QImage> prev = vchar64::prepareSourcePreviewImage(base, hires_fit);
        QVERIFY(prev.isOk());
        QCOMPARE(prev.value().size(), QSize(320, 200));
        const vchar64::Result<vchar64::ImageConversionOutput> conv = vchar64::convertImageToState(base, hires_fit);
        QVERIFY(conv.isOk());
        QCOMPARE(conv.value().state->mapSize(), QSize(40, 25));

        vchar64::ImageConversionOptions mc_dw = hires_fit;
        mc_dw.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        mc_dw.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> prev_dw = vchar64::prepareSourcePreviewImage(base, mc_dw);
        QVERIFY(prev_dw.isOk());
        QCOMPARE(prev_dw.value().size(), QSize(160, 200));
        const vchar64::Result<vchar64::ImageConversionOutput> conv_dw = vchar64::convertImageToState(base, mc_dw);
        QVERIFY(conv_dw.isOk());
        QCOMPARE(conv_dw.value().state->mapSize(), QSize(40, 25));

        mc_dw.doubleWideSourcePixels = false;
        const vchar64::Result<QImage> prev_nodw = vchar64::prepareSourcePreviewImage(base, mc_dw);
        QVERIFY(prev_nodw.isOk());
        QCOMPARE(prev_nodw.value().size(), QSize(320, 200));
    }

    // kOriginal non-multiple 13x11 px edge padding and snapping.
    {
        QImage odd(13, 11, QImage::Format_ARGB32);
        odd.fill(Palette::getColor(1).rgba());
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.alphaMatteColor = 6U;

        const vchar64::Result<QImage> prev = vchar64::prepareSourcePreviewImage(odd, opts);
        QVERIFY(prev.isOk());
        QCOMPARE(prev.value().size(), QSize(16, 16));
        QCOMPARE(prev.value().pixelColor(15, 15).rgba(), Palette::getColor(6).rgba());

        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> prev_mc = vchar64::prepareSourcePreviewImage(odd, opts);
        QVERIFY(prev_mc.isOk());
        QCOMPARE(prev_mc.value().size(), QSize(16, 16)); // ceil(13/4)=4 chars -> 16px, ceil(11/8)=2 chars -> 16px.
        const vchar64::Result<vchar64::ImageConversionOutput> conv_mc = vchar64::convertImageToState(odd, opts);
        QVERIFY(conv_mc.isOk());
        QCOMPARE(conv_mc.value().state->mapSize(), QSize(4, 2));
    }

    // kOriginal 3x2 chars (24x16 px) with 2x2 tile size -> 2x1 tiles.
    {
        vchar64::ImageConversionOptions tile_opts;
        tile_opts.characterMode = State::CHARACTER_MODE_HIRES;
        tile_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        tile_opts.tileSize = QSize(2, 2);
        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(base, tile_opts);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().state->mapSize(), QSize(2, 1));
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
        const QImage ref_argb = indexed8.convertToFormat(QImage::Format_ARGB32);
        const QImage rgb32 = ref_argb.convertToFormat(QImage::Format_RGB32);
        const QImage gray8 = ref_argb.convertToFormat(QImage::Format_Grayscale8);
        const QImage premul = ref_argb.convertToFormat(QImage::Format_ARGB32_Premultiplied);

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;

        const vchar64::Result<vchar64::ImageConversionOutput> ref_res = vchar64::convertImageToState(ref_argb, opts);
        QVERIFY(ref_res.isOk());

        for (const QImage& fmt_img : { indexed8, rgb32, premul }) {
            const vchar64::Result<vchar64::ImageConversionOutput> fmt_res = vchar64::convertImageToState(fmt_img, opts);
            QVERIFY(fmt_res.isOk());
            AssertBuffersMatch(*fmt_res.value().state, *ref_res.value().state);
        }
        const vchar64::Result<vchar64::ImageConversionOutput> gray_res = vchar64::convertImageToState(gray8, opts);
        QVERIFY(gray_res.isOk());
    }
}

void TestImageConverter::testCropRegionAndPreserveFullCanvas()
{
    QImage src = MakeSolidBlockPatternImage(40, 25, 4, 8);
    vchar64::ImageConversionOptions opts;
    opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
    opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
    opts.doubleWideSourcePixels = true;
    opts.tileSize = QSize(2, 2);
    opts.sourceCharRegion = QRect(-3, 4, 13, 8); // Intersects to (0, 4, 10, 8)
    opts.preserveFullCanvasMap = false;

    const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(src, opts);
    QVERIFY(preview.isOk());
    QCOMPARE(preview.value().size(), QSize(160, 200));

    const vchar64::Result<vchar64::ImageConversionOutput> cropped = vchar64::convertImageToState(src, opts);
    QVERIFY(cropped.isOk());
    QCOMPARE(cropped.value().stats.mapSizeChars, QSize(10, 8));
    QCOMPARE(cropped.value().stats.mapSizeTiles, QSize(5, 4));
    QCOMPARE(cropped.value().state->mapSize(), QSize(5, 4));

    // Completely out-of-bounds crop fails cleanly.
    vchar64::ImageConversionOptions bad_crop = opts;
    bad_crop.sourceCharRegion = QRect(100, 100, 5, 5);
    QCOMPARE(vchar64::convertImageToState(src, bad_crop).error().code, vchar64::ErrorCode::InvalidDimensions);

    // preserveFullCanvasMap == true on 40x25 1x1 crop leaves unselected cells at tile 0 and colorMap >= 8.
    vchar64::ImageConversionOptions full_opts = opts;
    full_opts.tileSize = QSize(1, 1);
    full_opts.sourceCharRegion = QRect(5, 4, 10, 8);
    full_opts.preserveFullCanvasMap = true;
    const vchar64::Result<vchar64::ImageConversionOutput> full_res = vchar64::convertImageToState(src, full_opts);
    QVERIFY(full_res.isOk());
    const State& full_state = *full_res.value().state;
    QCOMPARE(full_state.mapSize(), QSize(40, 25));

    const State::MapBuffer& map = full_state.map();
    const State::ColorMapBuffer& cmap = full_state.colorMap();
    const QImage full_rendered = DocumentImageRenderer::renderMap(full_state, 0, false);
    QCOMPARE(full_rendered.size(), QSize(40 * 8, 25 * 8));
    const QRgb expected_bg_rgb = Palette::getColor(full_res.value().stats.resolvedBgColors[0]).rgba();
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t idx = static_cast<size_t>((y * 40) + x);
            QVERIFY((cmap[idx] & 0x0FU) >= 8U);
            if (!full_opts.sourceCharRegion.contains(x, y)) {
                QCOMPARE(map[idx], uint16_t { 0U });
                for (int ly = 0; ly < 8; ++ly) {
                    const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(
                        full_rendered.constScanLine((y * 8) + ly)));
                    for (int lx = 0; lx < 8; ++lx) {
                        QCOMPARE(line[(x * 8) + lx], expected_bg_rgb);
                    }
                }
            }
        }
    }

    // preserveFullCanvasMap with forceFitCharLimit == true (> 256 unique glyphs) keeps
    // unselected cells blank $D021 background even after lossy char merging.
    {
        const QImage rich_mc = MakeSolidBlockPatternImage(20, 16, 4, 8);
        vchar64::ImageConversionOptions fit_full_opts;
        fit_full_opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        fit_full_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        fit_full_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        fit_full_opts.doubleWideSourcePixels = true;
        fit_full_opts.tileSize = QSize(1, 1);
        fit_full_opts.sourceCharRegion = QRect(1, 1, 18, 15);
        fit_full_opts.preserveFullCanvasMap = true;
        fit_full_opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(rich_mc, fit_full_opts);
        QVERIFY(fit_res.isOk());
        QVERIFY(!fit_res.value().stats.exceededCharLimit);
        const QImage fit_rendered = DocumentImageRenderer::renderMap(*fit_res.value().state, 0, false);
        const QRgb fit_bg_rgb = Palette::getColor(fit_res.value().stats.resolvedBgColors[0]).rgba();
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 20; ++x) {
                if (fit_full_opts.sourceCharRegion.contains(x, y)) {
                    continue;
                }
                for (int ly = 0; ly < 8; ++ly) {
                    const QRgb* const line = static_cast<const QRgb*>(static_cast<const void*>(
                        fit_rendered.constScanLine((y * 8) + ly)));
                    for (int lx = 0; lx < 8; ++lx) {
                        QCOMPARE(line[(x * 8) + lx], fit_bg_rgb);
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
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.adjustments.saturation = -100;
        const vchar64::Result<QImage> prev = vchar64::prepareSourcePreviewImage(colorful, opts);
        QVERIFY(prev.isOk());
        const QColor px = prev.value().pixelColor(0, 0);
        QCOMPARE(px.red(), px.green());
        QCOMPARE(px.green(), px.blue());
    }

    // Brightness +100 -> White (1), -100 -> Black (0).
    {
        vchar64::ImageConversionOptions bright_opts;
        bright_opts.characterMode = State::CHARACTER_MODE_HIRES;
        bright_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        bright_opts.adjustments.brightness = 100;
        const vchar64::Result<vchar64::ImageConversionOutput> bright = vchar64::convertImageToState(colorful, bright_opts);
        QVERIFY(bright.isOk());
        QCOMPARE(bright.value().stats.resolvedBgColors[0], uint8_t { 1U });

        bright_opts.adjustments.brightness = -100;
        const vchar64::Result<vchar64::ImageConversionOutput> dark = vchar64::convertImageToState(colorful, bright_opts);
        QVERIFY(dark.isOk());
        QCOMPARE(dark.value().stats.resolvedBgColors[0], uint8_t { 0U });
    }

    // Contrast & Gamma shift midtones monotonically.
    {
        QImage mid(8, 8, QImage::Format_ARGB32);
        mid.fill(QColor(96, 96, 96));

        vchar64::ImageConversionOptions opts;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.adjustments.gamma = 0.20;
        const int bright_gamma_r = vchar64::prepareSourcePreviewImage(mid, opts).value().pixelColor(0, 0).red();
        opts.adjustments.gamma = 3.00;
        const int dark_gamma_r = vchar64::prepareSourcePreviewImage(mid, opts).value().pixelColor(0, 0).red();
        QVERIFY(bright_gamma_r > 96);
        QVERIFY(dark_gamma_r < 96);

        opts.adjustments.gamma = 1.0;
        opts.adjustments.contrast = 100;
        const int high_contrast_r = vchar64::prepareSourcePreviewImage(mid, opts).value().pixelColor(0, 0).red();
        QVERIFY(high_contrast_r < 96);
    }

    // Transparent PNG with hidden black/magenta RGB next to opaque white -> zero dark/magenta fringe when scaled smoothly over White matte (1).
    {
        QImage alpha_src(16, 16, QImage::Format_ARGB32);
        for (int y = 0; y < 16; ++y) {
            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(alpha_src.scanLine(y)));
            for (int x = 0; x < 16; ++x) {
                if (x < 8) {
                    line[x] = (y < 8) ? qRgba(0, 0, 0, 0) : qRgba(255, 0, 255, 0);
                } else {
                    line[x] = qRgba(255, 255, 255, 255);
                }
            }
        }

        vchar64::ImageConversionOptions matte_opts;
        matte_opts.characterMode = State::CHARACTER_MODE_HIRES;
        matte_opts.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        matte_opts.customCharSize = QSize(4, 4);
        matte_opts.smoothScaling = true;
        matte_opts.alphaMatteColor = 1U; // White

        const vchar64::Result<QImage> prev = vchar64::prepareSourcePreviewImage(alpha_src, matte_opts);
        QVERIFY(prev.isOk());
        for (int y = 0; y < prev.value().height(); ++y) {
            for (int x = 0; x < prev.value().width(); ++x) {
                QCOMPARE(prev.value().pixelColor(x, y), QColor(255, 255, 255));
            }
        }

        const vchar64::Result<vchar64::ImageConversionOutput> conv = vchar64::convertImageToState(alpha_src, matte_opts);
        QVERIFY(conv.isOk());
        QCOMPARE(conv.value().stats.resolvedBgColors[0], uint8_t { 1U });
        const QImage rendered = DocumentImageRenderer::renderMap(*conv.value().state, 0, false);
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
            const int v = std::clamp(((y * 16) + x), 0, 255);
            gradient.setPixelColor(x, y, QColor(v, v, v));
        }
    }

    // ditherStrength == 0 produces bit-identical output to kNone.
    vchar64::ImageConversionOptions base_opts;
    base_opts.characterMode = State::CHARACTER_MODE_HIRES;
    base_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
    base_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
    base_opts.manualBgColors = { 0U, 11U, 12U, 15U };
    base_opts.ditherMode = vchar64::ImageDitherMode::kNone;
    const vchar64::Result<vchar64::ImageConversionOutput> ref_none_res = vchar64::convertImageToState(gradient, base_opts);
    QVERIFY(ref_none_res.isOk());

    for (const vchar64::ImageDitherMode mode : {
             vchar64::ImageDitherMode::kFloydSteinberg,
             vchar64::ImageDitherMode::kBayer2x2,
             vchar64::ImageDitherMode::kBayer4x4,
         }) {
        vchar64::ImageConversionOptions zero_opts = base_opts;
        zero_opts.ditherMode = mode;
        zero_opts.ditherStrength = 0;
        const vchar64::Result<vchar64::ImageConversionOutput> zero_res = vchar64::convertImageToState(gradient, zero_opts);
        QVERIFY(zero_res.isOk());
        AssertBuffersMatch(*zero_res.value().state, *ref_none_res.value().state);
    }

    // Smooth gradient across an 8x8 Hi-Res cell with Floyd-Steinberg & Bayer 4x4 produces mixed bits.
    QImage single_cell(8, 8, QImage::Format_ARGB32);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int v = 90 + ((y * 8 + x) / 2); // Clustered around midtone between Black (0) & White (1)
            single_cell.setPixelColor(x, y, QColor(v, v, v));
        }
    }
    for (const vchar64::ImageDitherMode mode : {
             vchar64::ImageDitherMode::kFloydSteinberg,
             vchar64::ImageDitherMode::kBayer2x2,
             vchar64::ImageDitherMode::kBayer4x4,
         }) {
        vchar64::ImageConversionOptions dither_opts = base_opts;
        dither_opts.ditherMode = mode;
        dither_opts.ditherStrength = 100;
        dither_opts.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        dither_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        dither_opts.manualBgColors = { 0U, 11U, 12U, 15U };
        dither_opts.manualGlobalForeground = 1U;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(single_cell, dither_opts);
        QVERIFY(res.isOk());
        const State& st = *res.value().state;
        bool has_mixed_bits = false;
        for (int row = 0; row < 8; ++row) {
            const uint8_t b = st.charset()[static_cast<size_t>(row)];
            if (b != 0x00U && b != 0xFFU) {
                has_mixed_bits = true;
            }
        }
        QVERIFY(has_mixed_bits);
    }

    // Multicolor cell-aware Floyd-Steinberg steps over 4x8 fat pixels cleanly.
    {
        vchar64::ImageConversionOptions mc_fs = base_opts;
        mc_fs.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        mc_fs.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        mc_fs.ditherStrength = 100;
        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(gradient, mc_fs);
        QVERIFY(res.isOk());
        const QImage rendered = DocumentImageRenderer::renderMap(*res.value().state, 0, false);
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
                const int lum = (x * 255) / 31;
                ramp.setPixelColor(x, y, QColor(lum, lum, lum));
            }
        }
        for (const vchar64::ColorDistanceMetric metric : {
                 vchar64::ColorDistanceMetric::kPerceptualLab,
                 vchar64::ColorDistanceMetric::kWeightedRgb,
                 vchar64::ColorDistanceMetric::kLuminance,
             }) {
            vchar64::ImageConversionOptions m_opts;
            m_opts.characterMode = State::CHARACTER_MODE_HIRES;
            m_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
            m_opts.colorMetric = metric;
            const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(ramp, m_opts);
            QVERIFY(res.isOk());
            if (metric == vchar64::ColorDistanceMetric::kLuminance) {
                const QImage rendered = DocumentImageRenderer::renderMap(*res.value().state, 0, false);
                QCOMPARE(rendered.size(), QSize(32, 8));
                double prev_cell_luma = -1.0;
                for (int cx = 0; cx < 4; ++cx) {
                    double cell_luma_sum = 0.0;
                    for (int lx = 0; lx < 8; ++lx) {
                        const QRgb px = rendered.pixel((cx * 8) + lx, 0);
                        const double col_luma = (0.2126 * qRed(px)) + (0.7152 * qGreen(px)) + (0.0722 * qBlue(px));
                        cell_luma_sum += col_luma;
                    }
                    const double avg_cell_luma = cell_luma_sum / 8.0;
                    QVERIFY(avg_cell_luma >= prev_cell_luma - 1e-6);
                    prev_cell_luma = avg_cell_luma;
                }
                const QRgb left_px = rendered.pixel(0, 0);
                const QRgb right_px = rendered.pixel(31, 0);
                const double left_luma = (0.2126 * qRed(left_px)) + (0.7152 * qGreen(left_px)) + (0.0722 * qBlue(left_px));
                const double right_luma = (0.2126 * qRed(right_px)) + (0.7152 * qGreen(right_px)) + (0.0722 * qBlue(right_px));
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
            vchar64::ImageConversionOptions idx_none;
            idx_none.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            idx_none.doubleWideSourcePixels = true;
            idx_none.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
            idx_none.colorMetric = metric;
            idx_none.ditherMode = vchar64::ImageDitherMode::kNone;
            const vchar64::Result<vchar64::ImageConversionOutput> ref_idx = vchar64::convertIndexedToState(indexed_koala, idx_none);
            QVERIFY(ref_idx.isOk());

            for (const vchar64::ImageDitherMode mode : {
                     vchar64::ImageDitherMode::kFloydSteinberg,
                     vchar64::ImageDitherMode::kBayer2x2,
                     vchar64::ImageDitherMode::kBayer4x4,
                 }) {
                vchar64::ImageConversionOptions idx_zero = idx_none;
                idx_zero.ditherMode = mode;
                idx_zero.ditherStrength = 0;
                const vchar64::Result<vchar64::ImageConversionOutput> zero_idx = vchar64::convertIndexedToState(indexed_koala, idx_zero);
                QVERIFY(zero_idx.isOk());
                AssertBuffersMatch(*zero_idx.value().state, *ref_idx.value().state);
            }
        }
    }
}

void TestImageConverter::testEcmBankEncodingAnd64CharCap()
{
    // Identical 8x8 cross pattern over 4 distinct backgrounds -> <= 2 physical chars, 4 banks (0x00, 0x40, 0x80, 0xC0), >= 4 tiles.
    {
        QImage ecm_img(32, 8, QImage::Format_ARGB32);
        const std::array<uint8_t, 4> bgs = { 0U, 6U, 2U, 5U };
        for (int cell = 0; cell < 4; ++cell) {
            const QRgb bg = Palette::getColor(bgs[static_cast<size_t>(cell)]).rgba();
            const QRgb fg = Palette::getColor(1).rgba();
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const bool is_cross = (x == 3 || x == 4 || y == 3 || y == 4);
                    ecm_img.setPixelColor((cell * 8) + x, y, QColor::fromRgba(is_cross ? fg : bg));
                }
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = bgs;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(ecm_img, opts);
        QVERIFY(res.isOk());
        QVERIFY(res.value().stats.finalCharCount <= 2);
        QVERIFY(res.value().stats.finalTileCount >= 4);

        const std::vector<uint16_t>& table = res.value().state->tileTable();
        std::array<bool, 4> seen_banks { };
        for (const uint16_t entry : table) {
            seen_banks[(static_cast<unsigned int>(entry) >> 6U) & 0x03U] = true;
        }
        QVERIFY(seen_banks[0] && seen_banks[1] && seen_banks[2] && seen_banks[3]);
    }

    // > 64 unique glyphs (12x8 = 96 distinct blocks): overflow clamping vs opt-in force fit.
    {
        const QImage rich_ecm = MakeSolidBlockPatternImage(12, 8, 8, 8);
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> over = vchar64::convertImageToState(rich_ecm, opts);
        QVERIFY(over.isOk());
        QCOMPARE(over.value().stats.charLimit, 64);
        QVERIFY(over.value().stats.exceededCharLimit);
        QCOMPARE(over.value().stats.finalCharCount, 64);
        for (const uint16_t entry : over.value().state->tileTable()) {
            QVERIFY((entry & 0x3FU) < 64U);
        }

        opts.deduplicateChars = true;
        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted = vchar64::convertImageToState(rich_ecm, opts);
        QVERIFY(fitted.isOk());
        QVERIFY(!fitted.value().stats.exceededCharLimit);
        QVERIFY(fitted.value().stats.finalCharCount <= 64);
        QVERIFY(fitted.value().stats.mergedCharsCount > 0);
        const QImage rendered = DocumentImageRenderer::renderMap(*fitted.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(96, 64));
    }
}

void TestImageConverter::testDeduplicationAndOptInForceFitBudgets()
{
    // 300 unique 8x8 chars (20x15 grid).
    {
        const QImage rich = MakeSolidBlockPatternImage(20, 15, 8, 8);
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> over = vchar64::convertImageToState(rich, opts);
        QVERIFY(over.isOk());
        QVERIFY(over.value().state != nullptr);
        QVERIFY(over.value().stats.exceededCharLimit);
        QCOMPARE(over.value().stats.finalCharCount, 256);

        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted = vchar64::convertImageToState(rich, opts);
        QVERIFY(fitted.isOk());
        QVERIFY(!fitted.value().stats.exceededCharLimit);
        QVERIFY(fitted.value().stats.finalCharCount <= 256);
        QVERIFY(fitted.value().stats.mergedCharsCount >= 44);

        vchar64::ImageConversionOptions no_dedup = opts;
        no_dedup.deduplicateChars = false;
        const vchar64::Result<vchar64::ImageConversionOutput> no_dedup_res = vchar64::convertImageToState(rich, no_dedup);
        QVERIFY(no_dedup_res.isOk());
        QVERIFY(no_dedup_res.value().stats.exceededCharLimit);

        vchar64::ImageConversionOptions cap32 = opts;
        cap32.maxChars = 32;
        const vchar64::Result<vchar64::ImageConversionOutput> cap32_res = vchar64::convertImageToState(rich, cap32);
        QVERIFY(cap32_res.isOk());
        QVERIFY(cap32_res.value().stats.finalCharCount <= 32);
    }

    // Multicolor 2bpp CIELAB pair distance prefers merging Black (00) with Red (2 = pen 11, popcount 64)
    // over White (1 = pen 10, popcount 32), whereas raw Hamming popcount would pick White.
    {
        // Build an indexed 4x1 char MC image with 3 unique glyphs: Black (cells 0-1, weight 2),
        // Red (cell 2, weight 1), and White (cell 3, weight 1), then force maxChars = 2.
        vchar64::IndexedC64Image mc_idx;
        mc_idx.width = 12;
        mc_idx.height = 8;
        mc_idx.doubleWidePixels = true;
        mc_idx.pixels.resize(12U * 8U, 0U);
        // Resize to 16x8 (4 chars wide) so Black repeats twice (weight 2), keeping min_weight == 1 for all pairs.
        mc_idx.width = 16;
        mc_idx.pixels.assign(16U * 8U, 0U);
        for (int y = 0; y < 8; ++y) {
            for (int x = 8; x < 12; ++x) {
                mc_idx.pixels[static_cast<size_t>((y * 16) + x)] = 9U;
            }
            for (int x = 12; x < 16; ++x) {
                mc_idx.pixels[static_cast<size_t>((y * 16) + x)] = 1U; // White
            }
        }

        vchar64::ImageConversionOptions mc_fit;
        mc_fit.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        mc_fit.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        mc_fit.registerMode = vchar64::RegisterSelectionMode::kManual;
        mc_fit.manualBgColors = { 0U, 11U, 1U, 15U };
        mc_fit.manualGlobalForeground = 9U;
        // Overwrite cell 2 with Red (2 < 8) so VIC-II's 3-bit Color RAM encodes it directly without masking,
        // testing Black (0) vs Red (2) CIELAB proximity against Black (0) vs White (1).
        mc_fit.manualBgColors = { 0U, 11U, 1U, 15U };
        mc_fit.manualGlobalForeground = 2U; // Red (< 8)
        for (int y = 0; y < 8; ++y) {
            for (int x = 8; x < 12; ++x) {
                mc_idx.pixels[static_cast<size_t>((y * 16) + x)] = 2U; // Red (pen 11 -> 0xFF, popcount 64 from 0x00)
            }
        }
        mc_fit.forceFitCharLimit = true;
        mc_fit.maxChars = 2;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertIndexedToState(mc_idx, mc_fit);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.finalCharCount, 2);
        // Cell 2 (Red, 0xFF) must merge with Cell 0 (Black, 0x00), leaving White (0xAA) intact!
        const State::MapBuffer& map = res.value().state->map();
        QCOMPARE(map[0], map[2]);
        QVERIFY(map[3] != map[0]);
    }

    // Large > 1,024 unique glyphs (1,200 chars = 40x30) exercises pre-clustering fast path.
    {
        const QImage big = MakeSolidBlockPatternImage(40, 30, 8, 8);
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.forceFitCharLimit = true;
        QElapsedTimer timer;
        timer.start();
        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(big, opts);
        QVERIFY(res.isOk());
        QVERIFY(res.value().stats.uniqueCharsBeforeMerge > 1024);
        QVERIFY(res.value().stats.finalCharCount <= 256);
        QVERIFY(timer.elapsed() < 5000);
    }

    // > 1,024 unique 2x2 tiles (72x64 chars = 36x32 = 1,152 distinct 2x2 tiles) using <= 256 chars.
    {
        QImage tile_img(72 * 8, 64 * 8, QImage::Format_ARGB32);
        tile_img.fill(Palette::getColor(0).rgba());
        const QRgb fg = Palette::getColor(1).rgba();
        // Use 16 distinct 8x8 glyph patterns arranged into 1,152 unique 2x2 combinations.
        for (int ty = 0; ty < 32; ++ty) {
            for (int tx = 0; tx < 36; ++tx) {
                const int tid = (ty * 36) + tx; // 0..1151 < 16^4 = 65536
                const std::array<int, 4> sub_ids = {
                    tid & 0x0F,
                    (tid >> 4) & 0x0F,
                    (tid >> 8) & 0x0F,
                    ((tid >> 12) ^ (tid & 0x03)) & 0x0F,
                };
                for (int sy = 0; sy < 2; ++sy) {
                    for (int sx = 0; sx < 2; ++sx) {
                        const int pat = sub_ids[static_cast<size_t>((sy * 2) + sx)];
                        for (int ly = 0; ly < 8; ++ly) {
                            QRgb* const line = static_cast<QRgb*>(static_cast<void*>(
                                tile_img.scanLine((((ty * 2) + sy) * 8) + ly)));
                            for (int lx = 0; lx < 8; ++lx) {
                                if (((pat >> (lx % 4)) & 1) != 0 && ly == (lx % 4)) {
                                    line[(((tx * 2) + sx) * 8) + lx] = fg;
                                } else if (ly == 7 && lx <= pat % 8) {
                                    line[(((tx * 2) + sx) * 8) + lx] = fg;
                                }
                            }
                        }
                    }
                }
            }
        }

        vchar64::ImageConversionOptions t_opts;
        t_opts.characterMode = State::CHARACTER_MODE_HIRES;
        t_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        t_opts.tileSize = QSize(2, 2);
        t_opts.forceFitTileLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> over = vchar64::convertImageToState(tile_img, t_opts);
        QVERIFY(over.isOk());
        QVERIFY(over.value().stats.exceededTileLimit);
        QCOMPARE(over.value().state->maxTiles(), 1024);
        for (const uint16_t cell : over.value().state->map()) {
            QVERIFY(cell <= 1023U);
        }

        t_opts.forceFitTileLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fitted = vchar64::convertImageToState(tile_img, t_opts);
        QVERIFY(fitted.isOk());
        QVERIFY(!fitted.value().stats.exceededTileLimit);
        QVERIFY(fitted.value().stats.finalTileCount <= 1024);
        QVERIFY(fitted.value().stats.mergedTilesCount >= 128);
    }
}

void TestImageConverter::testRegisterSelectionAndManualPadding()
{
    QImage mono(16, 16, QImage::Format_ARGB32);
    mono.fill(Palette::getColor(2).rgba());

    vchar64::ImageConversionOptions opts;
    opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
    opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
    opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;

    const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(mono, opts);
    QVERIFY(res.isOk());
    const std::array<uint8_t, 4>& bgs = res.value().stats.resolvedBgColors;
    for (const uint8_t bg : bgs) {
        QVERIFY(bg < 16U);
    }
    QCOMPARE(bgs[0], uint8_t { 2U });
    QVERIFY(bgs[0] != bgs[1] && bgs[1] != bgs[2] && bgs[2] != bgs[3]);

    // kAutoMostUsedHigh prefers 8..15 for $D021..$D023.
    QImage hi_img(16, 16, QImage::Format_ARGB32);
    hi_img.fill(Palette::getColor(2).rgba());
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            hi_img.setPixelColor(x, y, Palette::getColor(11));
        }
    }
    for (int y = 8; y < 16; ++y) {
        for (int x = 0; x < 8; ++x) {
            hi_img.setPixelColor(x, y, Palette::getColor(12));
        }
    }
    for (int y = 0; y < 8; ++y) {
        for (int x = 8; x < 16; ++x) {
            hi_img.setPixelColor(x, y, Palette::getColor(15));
        }
    }
    opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
    const vchar64::Result<vchar64::ImageConversionOutput> hi_res = vchar64::convertImageToState(hi_img, opts);
    QVERIFY(hi_res.isOk());
    QVERIFY(hi_res.value().stats.resolvedBgColors[0] >= 8U);
    QVERIFY(hi_res.value().stats.resolvedBgColors[1] >= 8U);
    QVERIFY(hi_res.value().stats.resolvedBgColors[2] >= 8U);

    // kManual preserves manualBgColors & manualGlobalForeground (with | 0x08U in MC).
    opts.registerMode = vchar64::RegisterSelectionMode::kManual;
    opts.manualBgColors = { 6U, 14U, 3U, 1U };
    opts.manualGlobalForeground = 5U;
    const vchar64::Result<vchar64::ImageConversionOutput> man_res = vchar64::convertImageToState(hi_img, opts);
    QVERIFY(man_res.isOk());
    QCOMPARE(man_res.value().stats.resolvedBgColors, opts.manualBgColors);
    QCOMPARE(man_res.value().stats.resolvedGlobalForeground, uint8_t { 13U });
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
    for (size_t r = 1U; r < 8U; ++r) {
        bitmap[r] = 0xFFU;
    }

    // Cell 1: High-index Color RAM (>= 8, e.g. 10 = Light Red) with unmasked upper nibble in colorRam.
    color_ram[1] = 0xFAU;
    for (size_t r = 0U; r < 8U; ++r) {
        bitmap[8U + r] = 0xFFU;
    }

    // 10,002-byte Koala defaults backgroundColor to 0.
    {
        QByteArray raw10002 = BuildSyntheticKoalaPayload(bitmap, screen_ram, color_ram, 9U, false);
        QBuffer dev(&raw10002);
        QVERIFY(dev.open(QIODevice::ReadOnly));
        const vchar64::Result<StateImport::KoalaBitmap> koala_res = StateImport::loadKoala(dev);
        QVERIFY(koala_res.isOk());
        QCOMPARE(koala_res.value().backgroundColor, uint8_t { 0U });

        const vchar64::IndexedC64Image idx = vchar64::decodeKoalaToIndexed(koala_res.value());
        QCOMPARE(idx.width, 160);
        QCOMPARE(idx.height, 200);
        QVERIFY(idx.doubleWidePixels);
        QCOMPARE(idx.pixels.size(), size_t { 32000U });
        QCOMPARE(idx.pixels[0], uint8_t { 0U }); // 00 -> bg=0
        QCOMPARE(idx.pixels[1], uint8_t { 11U }); // 01 -> scr_hi=11
        QCOMPARE(idx.pixels[2], uint8_t { 12U }); // 10 -> scr_lo=12
        QCOMPARE(idx.pixels[3], uint8_t { 2U }); // 11 -> col_ram=2
        QCOMPARE(idx.pixels[4], uint8_t { 10U }); // Cell 1: 11 -> col_ram=10 (masked & 0x0FU)
    }

    // 10,003-byte Koala with explicit bg=0 and multiple metrics / modes.
    QByteArray raw10003 = BuildSyntheticKoalaPayload(bitmap, screen_ram, color_ram, 0U, true);
    QBuffer dev3(&raw10003);
    QVERIFY(dev3.open(QIODevice::ReadOnly));
    const vchar64::Result<StateImport::KoalaBitmap> koala3 = StateImport::loadKoala(dev3);
    QVERIFY(koala3.isOk());

    const vchar64::IndexedC64Image indexed = vchar64::decodeKoalaToIndexed(koala3.value());
    const vchar64::Result<QImage> preview = vchar64::renderIndexedPreviewImage(indexed);
    QVERIFY(preview.isOk());
    QCOMPARE(preview.value().size(), QSize(160, 200));

    for (const vchar64::ColorDistanceMetric metric : {
             vchar64::ColorDistanceMetric::kLuminance,
             vchar64::ColorDistanceMetric::kPaletteCycle,
             vchar64::ColorDistanceMetric::kNeighbor,
         }) {
        for (const State::ForegroundColorMode fg_mode : {
                 State::FOREGROUND_COLOR_PER_TILE,
                 State::FOREGROUND_COLOR_PER_CHAR,
             }) {
            vchar64::ImageConversionOptions opts;
            opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
            opts.doubleWideSourcePixels = true;
            opts.foregroundColorMode = fg_mode;
            opts.colorMetric = metric;
            opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
            opts.preferLowForeground = true;
            opts.preserveFullCanvasMap = true;
            opts.sourceCharRegion = QRect(0, 0, 10, 8);
            opts.forceFitCharLimit = true;

            const vchar64::Result<vchar64::ImageConversionOutput> conv = vchar64::convertIndexedToState(indexed, opts);
            QVERIFY(conv.isOk());
            QCOMPARE(conv.value().state->mapSize(), QSize(40, 25));
            QVERIFY(conv.value().stats.finalCharCount <= 256);
            for (const uint8_t cm : conv.value().state->colorMap()) {
                QVERIFY((cm & 0x0FU) >= 8U);
            }
        }
    }

    // Verify kNeighbor proximity fallback on 5+ color 4x8 cell (never silently drops isolated illegal pixels to pen 00).
    {
        vchar64::IndexedC64Image cell5;
        cell5.width = 4;
        cell5.height = 8;
        cell5.doubleWidePixels = true;
        cell5.pixels.assign(32U, 2U); // Majority Red (< 8)
        cell5.pixels[0] = 4U; // (0,0) = Violet (illegal)
        cell5.pixels[1] = 5U; // (1,0) = Green (illegal)
        cell5.pixels[4] = 6U; // (0,1) = Blue (illegal)
        cell5.pixels[5] = 7U; // (1,1) = Yellow (illegal)

        vchar64::ImageConversionOptions nb_opts;
        nb_opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        nb_opts.doubleWideSourcePixels = true;
        nb_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        nb_opts.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        nb_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        nb_opts.manualBgColors = { 1U, 15U, 13U, 0U }; // $D021=White, $D022=LtGrey, $D023=LtGreen

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertIndexedToState(cell5, nb_opts);
        QVERIFY(res.isOk());
        // (0,0) Violet must NOT drop to pen 00 (White = $D021); proximity fallback maps it to Red (pen 11).
        const uint8_t row0 = res.value().state->charset()[0];
        const unsigned int pen00 = (static_cast<unsigned int>(row0) >> 6U) & 0x03U;
        QVERIFY(pen00 != 0U);
        QCOMPARE(pen00, 3U);
    }

    // Verify kNeighbor maps high-index (>= 8) Color RAM foreground (e.g. Light Red = 10)
    // to pen 3 ((fg & 0x07U) | 0x08U) instead of smearing to bordering $D02x background pixels.
    {
        vchar64::IndexedC64Image hi_cell;
        hi_cell.width = 4;
        hi_cell.height = 8;
        hi_cell.doubleWidePixels = true;
        hi_cell.pixels.assign(32U, 0U); // Border = $D021 (Black = 0)
        for (int y = 1; y < 7; ++y) {
            for (int x = 1; x < 3; ++x) {
                hi_cell.pixels[static_cast<size_t>((y * 4) + x)] = 10U; // Light Red (10 >= 8)
            }
        }

        vchar64::ImageConversionOptions hi_nb_opts;
        hi_nb_opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        hi_nb_opts.doubleWideSourcePixels = true;
        hi_nb_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        hi_nb_opts.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        hi_nb_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        hi_nb_opts.manualBgColors = { 0U, 11U, 12U, 0U }; // $D021=0, $D022=11, $D023=12

        const vchar64::Result<vchar64::ImageConversionOutput> hi_nb_res = vchar64::convertIndexedToState(hi_cell, hi_nb_opts);
        QVERIFY(hi_nb_res.isOk());
        const State& hi_state = *hi_nb_res.value().state;
        const uint8_t tile_color = hi_state.tileColors()[0];
        QVERIFY((tile_color & 0x08U) != 0U);
        QCOMPARE(tile_color, static_cast<uint8_t>((tile_color & 0x07U) | 0x08U));
        QVERIFY((tile_color & 0x07U) != 0U);

        for (int y = 0; y < 8; ++y) {
            const uint8_t row_byte = hi_state.charset()[static_cast<size_t>(y)];
            for (int x = 0; x < 4; ++x) {
                const unsigned int pen = (static_cast<unsigned int>(row_byte) >> static_cast<unsigned int>(6 - (x * 2))) & 0x03U;
                const bool is_interior = (y >= 1 && y <= 6 && x >= 1 && x <= 2);
                QCOMPARE(pen, is_interior ? 3U : 0U);
            }
        }
    }

    // Verify preferLowForeground == true vs false on cell dominated by color >= 8 alongside lower-count color < 8.
    {
        vchar64::IndexedC64Image low_test;
        low_test.width = 4;
        low_test.height = 8;
        low_test.doubleWidePixels = true;
        low_test.pixels.assign(32U, 10U); // 30 pixels of Light Red (10, >= 8)
        low_test.pixels[0] = 6U; // 2 pixels of Blue (6, < 8)
        low_test.pixels[1] = 6U;

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.doubleWideSourcePixels = true;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        opts.colorMetric = vchar64::ColorDistanceMetric::kLuminance;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 11U, 12U, 15U };

        opts.preferLowForeground = true;
        const vchar64::Result<vchar64::ImageConversionOutput> low_res = vchar64::convertIndexedToState(low_test, opts);
        QVERIFY(low_res.isOk());
        QCOMPARE(static_cast<int>(low_res.value().state->tileColors()[0] & 0x07U), 6);

        opts.preferLowForeground = false;
        const vchar64::Result<vchar64::ImageConversionOutput> hi_res = vchar64::convertIndexedToState(low_test, opts);
        QVERIFY(hi_res.isOk());
        QVERIFY(static_cast<int>(hi_res.value().state->tileColors()[0] & 0x07U) != 6);
    }
}

void TestImageConverter::testEncodedPngBmpJpgRoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    QImage img(32, 32, QImage::Format_ARGB32);
    img.fill(qRgba(0, 0, 0, 0));
    for (int y = 4; y < 28; ++y) {
        for (int x = 4; x < 28; ++x) {
            img.setPixelColor(x, y, ((x + y) % 4 == 0) ? Palette::getColor(7) : Palette::getColor(2));
        }
    }

    for (const QString& ext : { QStringLiteral("png"), QStringLiteral("bmp"), QStringLiteral("jpg") }) {
        const QString path = temp_dir.filePath(QStringLiteral("sample.") + ext);
        QVERIFY(img.save(path));

        QImageReader reader(path);
        reader.setAutoTransform(true);
        const QImage loaded = reader.read();
        QVERIFY(!loaded.isNull());

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        opts.customCharSize = QSize(4, 4);
        opts.tileSize = QSize(2, 2);

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(loaded, opts, path);
        QVERIFY(res.isOk());
        const QImage rendered = DocumentImageRenderer::renderMap(*res.value().state, 0, false);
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
        const QImage img = load_fixture(QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(128, 64));
        QVERIFY(img.hasAlphaChannel());

        vchar64::ImageConversionOptions per_char_opts;
        per_char_opts.characterMode = State::CHARACTER_MODE_HIRES;
        per_char_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        per_char_opts.tileSize = QSize(2, 2);
        per_char_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        per_char_opts.alphaMatteColor = 0U;

        const vchar64::Result<vchar64::ImageConversionOutput> per_char_res = vchar64::convertImageToState(
            img, per_char_opts, QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(per_char_res.isOk());
        QCOMPARE(per_char_res.value().stats.mapSizeTiles, QSize(8, 4));
        QVERIFY(!per_char_res.value().stats.exceededCharLimit);
        QVERIFY(per_char_res.value().stats.finalTileCount <= 4);

        vchar64::ImageConversionOptions per_tile_opts = per_char_opts;
        per_tile_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        const vchar64::Result<vchar64::ImageConversionOutput> per_tile_res = vchar64::convertImageToState(
            img, per_tile_opts, QStringLiteral("test_hires_tileset_2x2.png"));
        QVERIFY(per_tile_res.isOk());
        QVERIFY(per_char_res.value().stats.finalTileCount < per_tile_res.value().stats.finalTileCount);

        vchar64::ImageConversionOptions matte_opts = per_char_opts;
        matte_opts.smoothScaling = true;
        matte_opts.scaleMode = vchar64::ImageScaleMode::kCustomChars;
        matte_opts.customCharSize = QSize(16, 8);
        matte_opts.alphaMatteColor = 1U;
        const vchar64::Result<QImage> preview = vchar64::prepareSourcePreviewImage(img, matte_opts);
        QVERIFY(preview.isOk());
        QCOMPARE(preview.value().pixel(16, 0), Palette::getColor(1).rgba());
    }

    // 2. Native 160x200 double-wide Multicolor BMP scene: verifies 40x25 aspect and bit-3 flags.
    {
        const QImage img = load_fixture(QStringLiteral("test_multicolor_scene_160x200.bmp"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(160, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = true;
        opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
        opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_multicolor_scene_160x200.bmp"));
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.mapSizeChars, QSize(40, 25));
        QVERIFY(!res.value().stats.exceededCharLimit);
        const State& state = *res.value().state;
        QVERIFY((static_cast<unsigned>(state.getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
        for (uint8_t color_entry : state.colorMap()) {
            QVERIFY((color_entry & 0x0FU) >= 8U);
        }
        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), QSize(320, 200));
    }

    // 3. Extended Color Mode 4-bank PNG: verifies <= 64 shared physical glyphs and all 4 0xC0 banks.
    {
        const QImage img = load_fixture(QStringLiteral("test_ecm_4bg_banks.png"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(128, 64));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 6U, 11U, 9U };

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_ecm_4bg_banks.png"));
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.mapSizeChars, QSize(16, 8));
        QVERIFY(!res.value().stats.exceededCharLimit);
        QVERIFY(res.value().stats.finalCharCount <= 16);

        std::array<bool, 4> banks_seen { false, false, false, false };
        for (const uint16_t entry : res.value().state->tileTable()) {
            banks_seen[(entry >> 6U) & 0x03U] = true;
            QVERIFY((entry & 0x3FU) < static_cast<uint16_t>(State::ECM_CHAR_COUNT));
        }
        QVERIFY(banks_seen[0] && banks_seen[1] && banks_seen[2] && banks_seen[3]);
    }

    // 4. Colorful gradient JPEG: verifies Floyd-Steinberg dithering, >256 overflow, and opt-in force-fit.
    {
        const QImage img = load_fixture(QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(320, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        opts.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        opts.ditherStrength = 80;
        opts.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> raw_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(raw_res.isOk());
        QVERIFY(raw_res.value().stats.exceededCharLimit);
        QVERIFY(raw_res.value().stats.uniqueCharsBeforeMerge > 256);

        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_photo_dither_gradient.jpg"));
        QVERIFY(fit_res.isOk());
        QVERIFY(!fit_res.value().stats.exceededCharLimit);
        QVERIFY(fit_res.value().stats.finalCharCount <= 256);
        QVERIFY(fit_res.value().stats.mergedCharsCount > 0);
    }

    // 5. Oversized 640x400 PNG test card: verifies Fit 40x25 smooth downscaling cleanly.
    {
        const QImage img = load_fixture(QStringLiteral("test_oversized_640x400_smooth.png"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(640, 400));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        opts.smoothScaling = true;
        opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_oversized_640x400_smooth.png"));
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.mapSizeChars, QSize(40, 25));
        QVERIFY(!res.value().stats.exceededCharLimit);
        const QImage rendered = DocumentImageRenderer::renderMap(*res.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(320, 200));
    }

    // 6. Amiga OCS 32-color 12-bit copper + Boing sphere PNG: verifies Multicolor 2x2 Bayer dithering & force-fit.
    {
        const QImage img = load_fixture(QStringLiteral("test_amiga_ocs_copper_320x200.png"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(320, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.tileSize = QSize(2, 2);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.ditherMode = vchar64::ImageDitherMode::kBayer4x4;
        opts.ditherStrength = 60;
        opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_amiga_ocs_copper_320x200.png"));
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.mapSizeTiles, QSize(20, 13));
        QVERIFY(!res.value().stats.exceededCharLimit);
        QVERIFY(res.value().stats.finalCharCount <= 256);
        QVERIFY((static_cast<unsigned>(res.value().state->getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU) >= 8U);
    }

    // 7. DOS EGA 16-color RGBI platformer BMP: verifies CIELAB vs Weighted RGB matching and 2x2 tile dedup.
    {
        const QImage img = load_fixture(QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(320, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.tileSize = QSize(2, 2);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.colorMetric = vchar64::ColorDistanceMetric::kPerceptualLab;
        opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> lab_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(lab_res.isOk());
        QVERIFY(!lab_res.value().stats.exceededCharLimit);
        QVERIFY(lab_res.value().stats.finalTileCount < (20 * 13));

        opts.colorMetric = vchar64::ColorDistanceMetric::kWeightedRgb;
        const vchar64::Result<vchar64::ImageConversionOutput> rgb_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_dos_ega_platformer_320x200.bmp"));
        QVERIFY(rgb_res.isOk());
        QVERIFY(!rgb_res.value().stats.exceededCharLimit);
    }

    // 8. Atari ST 16-color 9-bit RPG tilemap PNG: verifies 2x2 tile dedup over cropped 20x12 RPG playfield.
    {
        const QImage img = load_fixture(QStringLiteral("test_atari_st_rpg_tileset_320x200.png"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(320, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.tileSize = QSize(2, 2);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.sourceCharRegion = QRect(0, 1, 40, 24);
        opts.forceFitCharLimit = true;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_atari_st_rpg_tileset_320x200.png"));
        QVERIFY(res.isOk());
        QCOMPARE(res.value().stats.mapSizeTiles, QSize(20, 12));
        QVERIFY(!res.value().stats.exceededCharLimit);
        QVERIFY(res.value().stats.finalTileCount < 64);
    }

    // 9. DOS VGA Mode 13h 256-color corridor JPEG: verifies >256 overflow gating & opt-in force-fit.
    {
        const QImage img = load_fixture(QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), QSize(320, 200));

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        opts.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        opts.ditherStrength = 75;
        opts.forceFitCharLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> raw_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(raw_res.isOk());
        QVERIFY(raw_res.value().stats.exceededCharLimit);
        QVERIFY(raw_res.value().stats.uniqueCharsBeforeMerge > 256);

        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(
            img, opts, QStringLiteral("test_dos_vga_mode13h_320x200.jpg"));
        QVERIFY(fit_res.isOk());
        QVERIFY(!fit_res.value().stats.exceededCharLimit);
        QVERIFY(fit_res.value().stats.finalCharCount <= 256);
        QVERIFY(fit_res.value().stats.mergedCharsCount > 0);
    }
}

void TestImageConverter::testBitmapHiResConversionAllColorModesAndDithering()
{
    // 1. PER_CHAR: Two adjacent 8x8 cells with disjoint 2-color pairs:
    // Cell (0,0): Blue (6) & Yellow (7); Cell (1,0): Green (5) & Light Red (10).
    // Verify lossless pixel match and canonical VmxLo < VmxHi polarity.
    {
        QImage src(16, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const bool pattern = ((x + y) & 1) != 0;
                src.setPixelColor(x, y, Palette::getColor(pattern ? 7 : 6));
                src.setPixelColor(x + 8, y, Palette::getColor(pattern ? 10 : 5));
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(state.screenColorMaps().size(), size_t { 1U });
        QCOMPARE(state.screenColorMaps()[0].size(), size_t { 2U });

        for (const uint8_t sc : state.screenColorMaps()[0]) {
            const uint8_t vmx_lo = static_cast<uint8_t>(sc & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>((sc >> 4U) & 0x0FU);
            QVERIFY(vmx_lo < vmx_hi);
        }
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0x76U });
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0xA5U });

        // Both cells share the exact same canonical checkerboard glyph, so dedup yields 1 char!
        QCOMPARE(res.value().stats.finalCharCount, 1);

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(rendered.size(), src.size());
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 16; ++x) {
                QCOMPARE(rendered.pixel(x, y), src.pixel(x, y));
            }
        }
    }

    // 2. PER_TILE: Two 2x2 tiles with identical glyph geometry but distinct screen colors.
    // Verify gated_screen_color keeps them distinct in tile_to_id dedup and renders losslessly.
    {
        QImage src(32, 16, QImage::Format_ARGB32);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                const bool pattern = ((x + y) & 1) != 0;
                src.setPixelColor(x, y, Palette::getColor(pattern ? 14 : 6));
                src.setPixelColor(x + 16, y, Palette::getColor(pattern ? 13 : 5));
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        opts.tileSize = QSize(2, 2);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(res.value().stats.finalTileCount, 2);
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0xE6U });
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0xD5U });

        const QImage rendered = DocumentImageRenderer::renderMap(state, 0, false);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 32; ++x) {
                QCOMPARE(rendered.pixel(x, y), src.pixel(x, y));
            }
        }
    }

    // 3. GLOBAL: Auto (canonical VmxLo < VmxHi) and Manual (manualBgColors[1]=VmxHi, [2]=VmxLo).
    {
        QImage src(16, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 16; ++x) {
                src.setPixelColor(x, y, Palette::getColor((x < 8) ? 2 : 7));
            }
        }

        vchar64::ImageConversionOptions auto_opts;
        auto_opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        auto_opts.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        auto_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        auto_opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        const vchar64::Result<vchar64::ImageConversionOutput> auto_res = vchar64::convertImageToState(src, auto_opts);
        QVERIFY2(auto_res.isOk(), qPrintable(auto_res.errorMessage()));
        QCOMPARE(auto_res.value().stats.resolvedBgColors[1], uint8_t { 7U }); // VmxHi
        QCOMPARE(auto_res.value().stats.resolvedBgColors[2], uint8_t { 2U }); // VmxLo
        QCOMPARE(auto_res.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR1), 7);
        QCOMPARE(auto_res.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR2), 2);

        vchar64::ImageConversionOptions manual_opts = auto_opts;
        manual_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        manual_opts.manualBgColors = { 0U, 14U, 6U, 0U }; // VmxHi = 14, VmxLo = 6
        const vchar64::Result<vchar64::ImageConversionOutput> manual_res = vchar64::convertImageToState(src, manual_opts);
        QVERIFY2(manual_res.isOk(), qPrintable(manual_res.errorMessage()));
        QCOMPARE(manual_res.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(manual_res.value().state->getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
    }

    // 4. Dithering (None, FloydSteinberg, Bayer2x2, Bayer4x4) + ditherStrength == 0 parity.
    {
        QImage grad(8, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const int v = 90 + (((y * 8) + x) / 2);
                grad.setPixelColor(x, y, QColor(v, v, v));
            }
        }

        vchar64::ImageConversionOptions base_opts;
        base_opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        base_opts.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        base_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        base_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        base_opts.manualBgColors = { 0U, 1U, 0U, 0U }; // White on Black
        base_opts.ditherMode = vchar64::ImageDitherMode::kNone;

        const vchar64::Result<vchar64::ImageConversionOutput> none_res = vchar64::convertImageToState(grad, base_opts);
        QVERIFY(none_res.isOk());

        for (const vchar64::ImageDitherMode mode : {
                 vchar64::ImageDitherMode::kFloydSteinberg,
                 vchar64::ImageDitherMode::kBayer2x2,
                 vchar64::ImageDitherMode::kBayer4x4,
             }) {
            vchar64::ImageConversionOptions zero_opts = base_opts;
            zero_opts.ditherMode = mode;
            zero_opts.ditherStrength = 0;
            const vchar64::Result<vchar64::ImageConversionOutput> zero_res = vchar64::convertImageToState(grad, zero_opts);
            QVERIFY(zero_res.isOk());
            AssertBuffersMatch(*zero_res.value().state, *none_res.value().state);

            vchar64::ImageConversionOptions full_opts = base_opts;
            full_opts.ditherMode = mode;
            full_opts.ditherStrength = 100;
            const vchar64::Result<vchar64::ImageConversionOutput> full_res = vchar64::convertImageToState(grad, full_opts);
            QVERIFY(full_res.isOk());
            bool has_mixed = false;
            for (int row = 0; row < 8; ++row) {
                const uint8_t b = full_res.value().state->charset()[static_cast<size_t>(row)];
                if (b != 0x00U && b != 0xFFU) {
                    has_mixed = true;
                }
            }
            QVERIFY(has_mixed);
        }
    }

    // 5. preserveFullCanvasMap == true: inactive cells get (alphaMatteColor << 4) | alphaMatteColor.
    {
        QImage src(32, 16, QImage::Format_ARGB32);
        src.fill(Palette::getColor(1).rgba());
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.sourceCharRegion = QRect(1, 0, 2, 1);
        opts.preserveFullCanvasMap = true;
        opts.alphaMatteColor = 6U; // Blue

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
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
        QImage src(8, 8, QImage::Format_ARGB32); // 2x1 cells in double-wide 4x8 native px
        // Cell 0: $D021=0, plus 11, 14, 15 (all >= 8 -> canonical VmxHi=11, VmxLo=14, CmxLo=15).
        // Cell 1: $D021=0, plus 1, 2, 3 (all < 8 -> canonical VmxHi=1, VmxLo=2, CmxLo=3, NO | 0x08U!).
        for (int y = 0; y < 8; ++y) {
            src.setPixelColor(0, y, Palette::getColor(0));
            src.setPixelColor(1, y, Palette::getColor(11));
            src.setPixelColor(2, y, Palette::getColor(14));
            src.setPixelColor(3, y, Palette::getColor(15));

            src.setPixelColor(4, y, Palette::getColor(0));
            src.setPixelColor(5, y, Palette::getColor(1));
            src.setPixelColor(6, y, Palette::getColor(2));
            src.setPixelColor(7, y, Palette::getColor(3));
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = true;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 0U, 0U, 0U };
        opts.maxChars = 1000;

        const vchar64::Result<QImage> prev = vchar64::prepareSourcePreviewImage(src, opts);
        QVERIFY(prev.isOk());
        QCOMPARE(prev.value().size(), QSize(8, 8));

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);

        // Verify canonical VmxHi <= VmxLo <= CmxLo and full 4-bit CmxLo (no | 0x08U).
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0xBEU }); // VmxHi=11(B), VmxLo=14(E)
        QCOMPARE(state.colorMap()[0], uint8_t { 15U }); // CmxLo=15
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0x12U }); // VmxHi=1, VmxLo=2
        QCOMPARE(state.colorMap()[1], uint8_t { 3U }); // CmxLo=3 (NOT 3|8=11!)

        // Both cells have identical canonical 00 01 10 11 bit patterns -> 1 deduplicated char!
        QCOMPARE(res.value().stats.finalCharCount, 1);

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

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
        opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        opts.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertIndexedToState(indexed, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0xACU }); // 10, 12
        QCOMPARE(state.colorMap()[0], uint8_t { 15U });
        QCOMPARE(state.screenColorMaps()[0][1], uint8_t { 0x24U }); // 2, 4
        QCOMPARE(state.colorMap()[1], uint8_t { 6U }); // Full 4-bit (< 8, no | 0x08U)
    }

    // 3. Double-wide false (320x200 display px) vs true (160x200 native px) on kFitC64Screen.
    {
        QImage base(32, 16, QImage::Format_ARGB32);
        base.fill(Palette::getColor(0).rgba());
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        opts.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
        opts.doubleWideSourcePixels = true;
        const vchar64::Result<QImage> prev_dw = vchar64::prepareSourcePreviewImage(base, opts);
        QVERIFY(prev_dw.isOk());
        QCOMPARE(prev_dw.value().size(), QSize(160, 200));

        opts.doubleWideSourcePixels = false;
        const vchar64::Result<QImage> prev_disp = vchar64::prepareSourcePreviewImage(base, opts);
        QVERIFY(prev_disp.isOk());
        QCOMPARE(prev_disp.value().size(), QSize(320, 200));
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

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = true;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 1U, 0U, 0U, 0U }; // $D021 = White (1)
        opts.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
        opts.ditherStrength = 100;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(bright_cell, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        // Unused triplet slots stay at $D021 (1), sorted -> VmxHi=1, VmxLo=1, CmxLo=15 (no phantom 0!).
        QCOMPARE(state.screenColorMaps()[0][0], uint8_t { 0x11U });
        QCOMPARE(state.colorMap()[0], uint8_t { 15U });
    }

    // 5. FOREGROUND_COLOR_GLOBAL (auto and manual $D021/VmxHi/VmxLo/CmxLo).
    {
        QImage src(4, 8, QImage::Format_ARGB32);
        for (int y = 0; y < 8; ++y) {
            src.setPixelColor(0, y, Palette::getColor(0));
            src.setPixelColor(1, y, Palette::getColor(5));
            src.setPixelColor(2, y, Palette::getColor(10));
            src.setPixelColor(3, y, Palette::getColor(14));
        }

        vchar64::ImageConversionOptions auto_opts;
        auto_opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        auto_opts.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        auto_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        auto_opts.doubleWideSourcePixels = true;
        auto_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        auto_opts.manualBgColors = { 0U, 5U, 10U, 0U };
        auto_opts.manualGlobalForeground = 14U;

        const vchar64::Result<vchar64::ImageConversionOutput> manual_res = vchar64::convertImageToState(src, auto_opts);
        QVERIFY2(manual_res.isOk(), qPrintable(manual_res.errorMessage()));
        const State& manual_state = *manual_res.value().state;
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 5);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 10);
        QCOMPARE(manual_state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);

        auto_opts.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
        const vchar64::Result<vchar64::ImageConversionOutput> auto_res = vchar64::convertImageToState(src, auto_opts);
        QVERIFY2(auto_res.isOk(), qPrintable(auto_res.errorMessage()));
        const State& auto_state = *auto_res.value().state;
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
        QImage src(16, 16, QImage::Format_ARGB32); // 4x2 chars in double-wide 4x8 native px -> two 2x2 tiles
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 8; ++x) {
                const int lane = x % 4;
                const std::array<int, 4> tile0_colors = { 0, 2, 5, 11 };
                const std::array<int, 4> tile1_colors = { 0, 6, 10, 14 };
                src.setPixelColor(x, y, Palette::getColor(tile0_colors[static_cast<size_t>(lane)]));
                src.setPixelColor(x + 8, y, Palette::getColor(tile1_colors[static_cast<size_t>(lane)]));
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        opts.tileSize = QSize(2, 2);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = true;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 0U, 0U, 0U };

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(src, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(state.mapSize(), QSize(2, 1));
        QCOMPARE(res.value().stats.finalTileCount, 2);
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
        const QImage full_1000 = MakeSolidBlockPatternImage(40, 25, 8, 8);
        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.maxChars = 1000;

        const vchar64::Result<vchar64::ImageConversionOutput> res = vchar64::convertImageToState(full_1000, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        const State& state = *res.value().state;
        QCOMPARE(res.value().stats.finalCharCount, 1000);
        QCOMPARE(res.value().stats.finalTileCount, 1000);
        QVERIFY(!res.value().stats.exceededCharLimit);
        QVERIFY(!res.value().stats.exceededTileLimit);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.charset().size(), size_t { 8000U });
        QCOMPARE(state.tileTable().size(), size_t { 1000U });
        QCOMPARE(state.tileTable()[999], uint16_t { 999U });

        // Force-fit down to 64 chars in Bitmap Hi-Res.
        opts.maxChars = 64;
        opts.forceFitCharLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(full_1000, opts);
        QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));
        QVERIFY(!fit_res.value().stats.exceededCharLimit);
        QCOMPARE(fit_res.value().stats.finalCharCount, 64);
        QCOMPARE(fit_res.value().stats.mergedCharsCount, 936);
        QCOMPARE(DocumentImageRenderer::renderMap(*fit_res.value().state, 0, false).size(), QSize(320, 200));
    }

    // 2. Repository fixtures (test_photo_dither_gradient.jpg & test_amiga_ocs_copper_320x200.png)
    // in both Bitmap Hi-Res and Bitmap Multicolor: lossless <= 1,000 chars and force-fit <= 256.
    for (const QString& fixture_name : {
             QStringLiteral("test_photo_dither_gradient.jpg"),
             QStringLiteral("test_amiga_ocs_copper_320x200.png"),
         }) {
        const QImage img = load_fixture(fixture_name);
        QVERIFY(!img.isNull());

        for (const State::CharacterMode mode : {
                 State::CHARACTER_MODE_BITMAP_HIRES,
                 State::CHARACTER_MODE_BITMAP_MULTICOLOR,
             }) {
            vchar64::ImageConversionOptions opts;
            opts.characterMode = mode;
            opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
            opts.scaleMode = vchar64::ImageScaleMode::kFitC64Screen;
            opts.ditherMode = vchar64::ImageDitherMode::kFloydSteinberg;
            opts.ditherStrength = 80;
            opts.maxChars = 1000;
            opts.forceFitCharLimit = false;

            const vchar64::Result<vchar64::ImageConversionOutput> full_res = vchar64::convertImageToState(
                img, opts, fixture_name);
            QVERIFY2(full_res.isOk(), qPrintable(full_res.errorMessage()));
            QVERIFY(!full_res.value().stats.exceededCharLimit);
            QVERIFY(!full_res.value().stats.exceededTileLimit);
            QVERIFY(full_res.value().stats.finalCharCount <= 1000);
            const QImage rendered = DocumentImageRenderer::renderMap(*full_res.value().state, 0, false);
            QCOMPARE(rendered.size(), QSize(320, 200));

            // Also verify opt-in forceFitCharLimit down to 256 chars works cleanly.
            opts.maxChars = 256;
            opts.forceFitCharLimit = true;
            const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(
                img, opts, fixture_name);
            QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));
            QVERIFY(!fit_res.value().stats.exceededCharLimit);
            QVERIFY(fit_res.value().stats.finalCharCount <= 256);
        }
    }

    // 3. Bitmap forceFitTileLimit (> 4,096 unique tiles) exercises RenderTilePixels()
    // in Bitmap Hi-Res and Bitmap Multicolor and verifies both overflow gating and fast fitting.
    for (const State::CharacterMode mode : {
             State::CHARACTER_MODE_BITMAP_HIRES,
             State::CHARACTER_MODE_BITMAP_MULTICOLOR,
         }) {
        const bool is_bmc = (mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        const int cell_w = is_bmc ? 4 : 8;
        constexpr int kCols = 65;
        constexpr int kRows = 64; // 65 * 64 = 4,160 (> 4,096)
        QImage tile_grid(kCols * cell_w, kRows * 8, QImage::Format_ARGB32);
        tile_grid.fill(Palette::getColor(0).rgba());

        // Construct 4,160 unique (glyph_pattern, screen_color) tiles using 40 distinct
        // 1-row patterns x 105 canonical color pairs so unique_tile_count == 4,160 > 4,096.
        for (int cy = 0; cy < kRows; ++cy) {
            for (int cx = 0; cx < kCols; ++cx) {
                const int idx = (cy * kCols) + cx;
                const int pattern = (idx % 40) + 1;
                const int color_pair_idx = idx / 40; // 0..103 (< 105 pairs for c0 in 1..14, c1 in c0+1..15)
                int c0 = 1;
                int c1 = 2;
                int rem = color_pair_idx;
                for (int a = 1; a < 15; ++a) {
                    const int span = 15 - a;
                    if (rem < span) {
                        c0 = a;
                        c1 = a + 1 + rem;
                        break;
                    }
                    rem -= span;
                }
                const QRgb rgb0 = Palette::getColor(c0).rgba();
                const QRgb rgb1 = Palette::getColor(c1).rgba();
                for (int ly = 0; ly < 8; ++ly) {
                    QRgb* const line = static_cast<QRgb*>(static_cast<void*>(tile_grid.scanLine((cy * 8) + ly)));
                    for (int lx = 0; lx < cell_w; ++lx) {
                        const bool use_c1 = (ly == 0)
                            ? (((pattern >> lx) & 1) != 0)
                            : ((ly == 1) && (((pattern >> (lx + 2)) & 1) != 0));
                        line[(cx * cell_w) + lx] = use_c1 ? rgb1 : rgb0;
                    }
                }
            }
        }

        vchar64::ImageConversionOptions tile_opts;
        tile_opts.characterMode = mode;
        tile_opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        tile_opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        tile_opts.doubleWideSourcePixels = is_bmc;
        tile_opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        tile_opts.manualBgColors = { 0U, 0U, 0U, 0U };
        tile_opts.maxChars = State::kMaxBitmapChars;
        tile_opts.deduplicateChars = true;
        tile_opts.deduplicateTiles = true;
        tile_opts.forceFitTileLimit = false;

        const vchar64::Result<vchar64::ImageConversionOutput> over_res = vchar64::convertImageToState(tile_grid, tile_opts);
        QVERIFY2(over_res.isOk(), qPrintable(over_res.errorMessage()));
        QVERIFY(over_res.value().stats.exceededTileLimit);
        QVERIFY(over_res.value().stats.uniqueTilesBeforeMerge > State::kMaxBitmapTiles);
        QCOMPARE(over_res.value().stats.finalTileCount, State::kMaxBitmapTiles);

        tile_opts.forceFitTileLimit = true;
        const vchar64::Result<vchar64::ImageConversionOutput> fit_res = vchar64::convertImageToState(tile_grid, tile_opts);
        QVERIFY2(fit_res.isOk(), qPrintable(fit_res.errorMessage()));
        QVERIFY(!fit_res.value().stats.exceededTileLimit);
        QVERIFY(fit_res.value().stats.finalTileCount <= State::kMaxBitmapTiles);
        QVERIFY(fit_res.value().stats.mergedTilesCount > 0);
        const QImage rendered = DocumentImageRenderer::renderMap(*fit_res.value().state, 0, false);
        QCOMPARE(rendered.size(), QSize(kCols * 8, kRows * 8));
    }
}

void TestImageConverter::testRejectPerCharDefAndBlendOddIndexedColumns()
{
    // 1. FOREGROUND_COLOR_PER_CHAR_DEF is rejected cleanly by both RGB and indexed entrypoints.
    {
        QImage src(8, 8, QImage::Format_ARGB32);
        src.fill(Palette::getColor(0).rgba());

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;

        const auto rgb_res = vchar64::convertImageToState(src, opts);
        QVERIFY(!rgb_res.isOk());
        QCOMPARE(rgb_res.error().code, vchar64::ErrorCode::UnsupportedFormat);

        vchar64::IndexedC64Image indexed;
        indexed.width = 8;
        indexed.height = 8;
        indexed.pixels.assign(64U, 0U);
        const auto idx_res = vchar64::convertIndexedToState(indexed, opts);
        QVERIFY(!idx_res.isOk());
        QCOMPARE(idx_res.error().code, vchar64::ErrorCode::UnsupportedFormat);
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

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = false;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 12U, 15U, 0U }; // Black, Medium Grey, Light Grey
        opts.manualGlobalForeground = 1U; // White

        const auto res = vchar64::convertIndexedToState(indexed, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

        // If odd columns were dropped (keeping only c0 == 0), every glyph byte would be 0x00.
        const State& state = *res.value().state;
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
        QImage img(12, 8, QImage::Format_ARGB32); // 3 double-wide 4x8 cells
        // Cell 0 (weight 1): solid Black (pen 00), with White FG elsewhere? Use 3 cells:
        // Cell 0: all Red ($D022=2) except 1 White (pen 11, fg=1) pixel -> mostly pen 01
        // Cell 1: all Black ($D021=0) + 1 pixel White (fg=1) -> pen 00 almost everywhere, rep_fg=1
        // Cell 2: all Red ($D022=2) -> pen 01 everywhere (closest to Cell 0 by 1 pixel!)
        // Verify forceFitCharLimit = true with maxChars = 2 cleanly produces 2 chars with no crash/NaN.
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 4; ++x) {
                img.setPixelColor(x, y, (x == 0 && y == 0) ? Palette::getColor(1) : Palette::getColor(2));
                img.setPixelColor(4 + x, y, (x == 0 && y == 0) ? Palette::getColor(1) : Palette::getColor(0));
                img.setPixelColor(8 + x, y, Palette::getColor(2));
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.doubleWideSourcePixels = true;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 2U, 5U, 0U }; // Black, Red, Green
        opts.deduplicateChars = true;
        opts.forceFitCharLimit = true;
        opts.maxChars = 2;

        const auto res = vchar64::convertImageToState(img, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(res.value().stats.finalCharCount, 2);
        // Cell 0 and Cell 2 (differing by 1 pixel) must merge together rather than Cell 1 merging with Cell 0/2.
        const State& state = *res.value().state;
        QCOMPARE(state.getTileCharIndex(static_cast<int>(state.map()[0]), 0, 0),
            state.getTileCharIndex(static_cast<int>(state.map()[2]), 0, 0));
        QVERIFY(state.getTileCharIndex(static_cast<int>(state.map()[1]), 0, 0)
            != state.getTileCharIndex(static_cast<int>(state.map()[2]), 0, 0));
    }

    // 2. FOREGROUND_COLOR_PER_CHAR forceFitTileLimit: color-agnostic tile merging pairs
    //    nearly identical shapes even when their first-seen cell colors differ.
    {
        // Build 3 distinct 2x2 Hi-Res tiles (4x2 chars = 32x16 px -> 2x1 tiles? Need > 1024 for Text!).
        // Verify clean PER_CHAR forceFitTileLimit completion on a 1,030-tile 2x2 Hi-Res grid.
        constexpr int kTileCols = 52;
        constexpr int kTileRows = 20; // 1,040 tiles (> 1,024 Text tile cap)
        QImage grid_img(kTileCols * 16, kTileRows * 8, QImage::Format_ARGB32);
        grid_img.fill(Palette::getColor(0).rgba());
        for (int ty = 0; ty < kTileRows; ++ty) {
            for (int tx = 0; tx < kTileCols; ++tx) {
                const int tid = (ty * kTileCols) + tx;
                const QColor fg = Palette::getColor(1 + (tid % 15));
                const int x0 = tx * 16;
                const int y0 = ty * 8;
                // Encode unique 12-bit pattern across row 0 of sub-cells (0,0) and (1,0).
                for (int bit = 0; bit < 12; ++bit) {
                    if (((tid >> bit) & 1) != 0) {
                        grid_img.setPixelColor(x0 + bit, y0, fg);
                    }
                }
                grid_img.setPixelColor(x0 + 15, y0 + 7, fg);
            }
        }

        vchar64::ImageConversionOptions opts;
        opts.characterMode = State::CHARACTER_MODE_HIRES;
        opts.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        opts.tileSize = QSize(2, 1);
        opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
        opts.registerMode = vchar64::RegisterSelectionMode::kManual;
        opts.manualBgColors = { 0U, 0U, 0U, 0U };
        opts.deduplicateChars = true;
        opts.deduplicateTiles = true;
        opts.forceFitCharLimit = true;
        opts.forceFitTileLimit = true;

        const auto res = vchar64::convertImageToState(grid_img, opts);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QVERIFY(!res.value().stats.exceededTileLimit);
        QVERIFY(res.value().stats.finalTileCount <= State::kMaxArbitraryTiles);
    }
}

QTEST_GUILESS_MAIN(TestImageConverter)

#include "tst_imageconverter.moc"
