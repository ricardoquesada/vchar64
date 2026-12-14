/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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
 * @file tst_stateimport.cpp
 * @brief Headless `QTest` suite verifying `StateImport` golden corpora and adversarial binary hardening.
 *
 * Validates lossless round-tripping across all 17 `.vchar64proj` repository fixtures,
 * CharPad `.ctm` v4/v5/v9 streams, VICE C64/C128 `.vsf` snapshots, Koala `.koa`/`.kla`
 * bitmaps (`10002` and `10003` bytes), and raw `.bin`/`.prg` dumps, plus regression
 * defenses against CTM v5 `num_tiles == 65535` heap overflows, `num_chars > 256`
 * stream misalignment, CTM v9 `$DA $Bn` block-marker/Bitmap-mode/tile-name
 * hardening, unmasked `0xFF` color nibbles, and zero-length VICE `.vsf` module
 * header infinite loops.
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using vchar64::test::SourcePath;

class SequentialBufferDevice final : public QIODevice {
public:
    explicit SequentialBufferDevice(QByteArray data)
        : _data(std::move(data))
    {
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override
    {
        return (_data.size() - _offset) + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char* dst, qint64 max_len) override
    {
        const qint64 avail = _data.size() - _offset;
        if (avail <= 0 || max_len <= 0) {
            return 0;
        }
        const qint64 to_read = std::min(avail, max_len);
        std::memcpy(dst, _data.constData() + _offset, static_cast<size_t>(to_read));
        _offset += to_read;
        return to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray _data;
    qsizetype _offset = 0;
};

// Random-access QIODevice backed by a QByteArray that counts exact bytes read so
// pre-allocation rejection tests stay deterministic regardless of CI CPU jitter.
class CountingBufferDevice final : public QIODevice {
public:
    explicit CountingBufferDevice(const QByteArray& data)
        : _data(data)
    {
    }

    bool isSequential() const override { return false; }
    qint64 size() const override { return _data.size(); }
    [[nodiscard]] qint64 bytesRead() const noexcept { return _bytesRead; }

protected:
    qint64 readData(char* dst, qint64 max_len) override
    {
        const qint64 cur = pos();
        if (cur >= _data.size() || max_len <= 0) {
            return 0;
        }
        const qint64 to_read = std::min(_data.size() - cur, max_len);
        std::memcpy(dst, _data.constData() + cur, static_cast<size_t>(to_read));
        _bytesRead += to_read;
        return to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray _data;
    qint64 _bytesRead = 0;
};

[[nodiscard]] QByteArray buildSyntheticCtm4(
    uint8_t expanded,
    uint8_t colorMode,
    uint8_t vicRes,
    const std::array<uint8_t, 4>& colors,
    uint16_t numCharsMinusOne,
    uint8_t numTilesMinusOne,
    uint8_t tileWidth,
    uint8_t tileHeight,
    uint16_t mapWidth,
    uint16_t mapHeight,
    uint8_t first256CharFill,
    uint8_t excessCharFill,
    uint8_t attrFill,
    uint8_t mapFill)
{
    StateImport::CTMHeader4 hdr { };
    std::memcpy(hdr.id, "CTM", 3);
    hdr.version = 4U;
    for (size_t i = 0; i < 4U; ++i) {
        hdr.colors[i] = colors[i];
    }
    hdr.color_mode = colorMode;
    hdr.vic_res = vicRes;
    hdr.num_chars = qToLittleEndian<quint16>(numCharsMinusOne);
    hdr.num_tiles = numTilesMinusOne;
    hdr.tile_width = tileWidth;
    hdr.tile_height = tileHeight;
    hdr.map_width = qToLittleEndian<quint16>(mapWidth);
    hdr.map_height = qToLittleEndian<quint16>(mapHeight);
    hdr.expanded = expanded;

    QByteArray out;
    out.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));

    const int numChars = static_cast<int>(numCharsMinusOne) + 1;
    const int numTiles = static_cast<int>(numTilesMinusOne) + 1;
    const int storedChars = std::min(numChars, 256);
    out.append(storedChars * 8, static_cast<char>(first256CharFill));
    if (numChars > storedChars) {
        out.append((numChars - storedChars) * 8, static_cast<char>(excessCharFill));
    }

    // Char attributes (numChars bytes)
    out.append(numChars, static_cast<char>(attrFill));

    // Cell attributes (numTiles * tw * th bytes)
    const int cellAttribs = numTiles * static_cast<int>(tileWidth) * static_cast<int>(tileHeight);
    if (cellAttribs > 0) {
        out.append(cellAttribs, static_cast<char>(0x77U));
    }

    // In color_mode == 1, CTM v4 includes an additional per-tile attribute block (numTiles bytes).
    if (colorMode == 1U) {
        out.append(numTiles, static_cast<char>(attrFill));
    }

    const int mapCells = static_cast<int>(mapWidth) * static_cast<int>(mapHeight);
    if (mapCells > 0) {
        out.append(mapCells, static_cast<char>(mapFill));
    }
    return out;
}

[[nodiscard]] QByteArray buildSyntheticCtm5(
    uint8_t flags,
    uint8_t colorMode,
    const std::array<uint8_t, 4>& colors,
    uint16_t numCharsMinusOne,
    uint16_t numTilesMinusOne,
    uint8_t tileWidth,
    uint8_t tileHeight,
    uint16_t mapWidth,
    uint16_t mapHeight,
    uint8_t first256CharFill,
    uint8_t excessCharFill,
    uint8_t attrFill,
    const std::vector<uint16_t>& mapCells)
{
    StateImport::CTMHeader5 hdr { };
    std::memcpy(hdr.id, "CTM", 3);
    hdr.version = 5U;
    for (size_t i = 0; i < 4U; ++i) {
        hdr.colors[i] = colors[i];
    }
    hdr.color_mode = colorMode;
    hdr.flags = flags;
    hdr.num_chars = qToLittleEndian<quint16>(numCharsMinusOne);
    hdr.num_tiles = qToLittleEndian<quint16>(numTilesMinusOne);
    hdr.tile_width = tileWidth;
    hdr.tile_height = tileHeight;
    hdr.map_width = qToLittleEndian<quint16>(mapWidth);
    hdr.map_height = qToLittleEndian<quint16>(mapHeight);

    QByteArray out;
    out.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));

    const int numChars = static_cast<int>(numCharsMinusOne) + 1;
    const int numTiles = static_cast<int>(numTilesMinusOne) + 1;
    const int storedChars = std::min(numChars, 256);
    out.append(storedChars * 8, static_cast<char>(first256CharFill));
    if (numChars > storedChars) {
        out.append((numChars - storedChars) * 8, static_cast<char>(excessCharFill));
    }

    // Char attributes block (numChars bytes) is always present in CTM v5.
    out.append(numChars, static_cast<char>(attrFill));

    // In color_mode == 1, CTM v5 follows char attributes with numTiles per-tile color bytes.
    if (colorMode == 1U) {
        out.append(numTiles, static_cast<char>(attrFill));
    }

    for (const uint16_t cell : mapCells) {
        uint8_t le[2] { };
        qToLittleEndian<quint16>(cell, le);
        out.append(reinterpret_cast<const char*>(le), 2);
    }

    return out;
}

[[nodiscard]] StateImport::VChar64V5ExtHeader makeV5ExtHeader(
    uint8_t tileLayoutMode,
    uint8_t mapCellWidth,
    uint16_t numTiles,
    uint16_t colorsCount,
    uint16_t addressTiles = 0x4800U,
    uint8_t mapExportWidth = 0U)
{
    StateImport::VChar64V5ExtHeader ext { };
    ext.tile_layout_mode = tileLayoutMode;
    ext.map_cell_width = mapCellWidth;
    ext.num_tiles = qToLittleEndian<quint16>(numTiles);
    ext.colors_count = qToLittleEndian<quint16>(colorsCount);
    ext.address_tiles = qToLittleEndian<quint16>(addressTiles);
    ext.map_export_width = mapExportWidth;
    return ext;
}

void appendV5ExtHeader(
    QByteArray& out,
    uint8_t tileLayoutMode,
    uint8_t mapCellWidth,
    uint16_t numTiles,
    uint16_t colorsCount,
    uint16_t addressTiles = 0x4800U,
    uint8_t mapExportWidth = 0U)
{
    const StateImport::VChar64V5ExtHeader ext = makeV5ExtHeader(
        tileLayoutMode,
        mapCellWidth,
        numTiles,
        colorsCount,
        addressTiles,
        mapExportWidth);
    out.append(reinterpret_cast<const char*>(&ext), static_cast<qsizetype>(sizeof(ext)));
}

struct SyntheticCtm9Options {
    uint8_t display_mode = 0U;
    uint8_t color_method = 0U;
    bool has_tile_system = false;
    uint8_t keymap = 0U;
    std::array<uint8_t, 4> bg_colors { 0U, 1U, 2U, 3U };
    std::array<uint8_t, 3> proj_colors { 14U, 0U, 0U };
    uint16_t num_chars = 16U;
    std::vector<uint8_t> charset_bytes;
    std::vector<uint8_t> char_materials;
    std::vector<uint8_t> char_colors;
    uint16_t num_tiles = 4U;
    uint8_t tile_width = 2U;
    uint8_t tile_height = 2U;
    std::vector<uint16_t> tile_data;
    std::vector<uint8_t> tile_colors;
    std::vector<uint8_t> tile_tags;
    std::vector<QByteArray> tile_names;
    uint16_t map_width = 4U;
    uint16_t map_height = 2U;
    std::vector<uint16_t> map_cells;
};

void appendCtm9Le16(QByteArray& out, uint16_t value)
{
    std::array<uint8_t, 2> raw { };
    qToLittleEndian<quint16>(value, raw.data());
    out.append(reinterpret_cast<const char*>(raw.data()), 2);
}

void appendCtm9BlockMarker(QByteArray& out, uint8_t& next_block_index)
{
    out.append(static_cast<char>(0xDAU));
    out.append(static_cast<char>(static_cast<uint8_t>(0xB0U | next_block_index)));
    ++next_block_index;
}

[[nodiscard]] QByteArray buildSyntheticCtm9(const SyntheticCtm9Options& opts)
{
    StateImport::CTMHeader9 hdr { };
    std::memcpy(hdr.id, "CTM", 3);
    hdr.version = 9U;
    hdr.display_mode = opts.display_mode;
    hdr.color_method = opts.color_method;
    hdr.keymap_and_flags = static_cast<uint8_t>(
        ((opts.keymap & 0x0FU) << 4U) | (opts.has_tile_system ? 0x01U : 0x00U));
    for (size_t i = 0U; i < 4U; ++i) {
        hdr.bg_colors[i] = opts.bg_colors[i];
    }
    for (size_t i = 0U; i < 3U; ++i) {
        hdr.proj_colors[i] = opts.proj_colors[i];
    }

    QByteArray out(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
    uint8_t block_index = 0U;

    // Block 0: Charset data
    appendCtm9BlockMarker(out, block_index);
    appendCtm9Le16(out, static_cast<uint16_t>(opts.num_chars - 1U));
    const size_t expected_charset_bytes = static_cast<size_t>(opts.num_chars) * 8U;
    if (opts.charset_bytes.size() == expected_charset_bytes) {
        out.append(
            reinterpret_cast<const char*>(opts.charset_bytes.data()),
            static_cast<qsizetype>(opts.charset_bytes.size()));
    } else {
        out.append(static_cast<qsizetype>(expected_charset_bytes), static_cast<char>(0xAAU));
    }

    // Block 1: Charset materials
    appendCtm9BlockMarker(out, block_index);
    if (opts.char_materials.size() == static_cast<size_t>(opts.num_chars)) {
        out.append(
            reinterpret_cast<const char*>(opts.char_materials.data()),
            static_cast<qsizetype>(opts.char_materials.size()));
    } else {
        out.append(static_cast<qsizetype>(opts.num_chars), static_cast<char>(0x00U));
    }

    // Optional Block: Charset colours (color_method == 2)
    const size_t color_stride = (opts.display_mode == 3U) ? 2U : ((opts.display_mode == 4U) ? 3U : 1U);
    if (opts.color_method == 2U) {
        appendCtm9BlockMarker(out, block_index);
        const size_t expected_char_color_bytes = static_cast<size_t>(opts.num_chars) * color_stride;
        if (opts.char_colors.size() == expected_char_color_bytes) {
            out.append(
                reinterpret_cast<const char*>(opts.char_colors.data()),
                static_cast<qsizetype>(opts.char_colors.size()));
        } else {
            out.append(static_cast<qsizetype>(expected_char_color_bytes), static_cast<char>(0x05U));
        }
    }

    // Optional Tile System blocks
    if (opts.has_tile_system) {
        // Tile data
        appendCtm9BlockMarker(out, block_index);
        appendCtm9Le16(out, static_cast<uint16_t>(opts.num_tiles - 1U));
        out.append(static_cast<char>(opts.tile_width));
        out.append(static_cast<char>(opts.tile_height));
        const size_t total_tile_cells = static_cast<size_t>(opts.num_tiles)
            * static_cast<size_t>(opts.tile_width)
            * static_cast<size_t>(opts.tile_height);
        if (opts.tile_data.size() == total_tile_cells) {
            for (const uint16_t cell : opts.tile_data) {
                appendCtm9Le16(out, cell);
            }
        } else {
            for (size_t i = 0U; i < total_tile_cells; ++i) {
                appendCtm9Le16(out, static_cast<uint16_t>(i % opts.num_chars));
            }
        }

        // Optional tile colours (color_method == 1)
        if (opts.color_method == 1U) {
            appendCtm9BlockMarker(out, block_index);
            const size_t expected_tile_color_bytes = static_cast<size_t>(opts.num_tiles) * color_stride;
            if (opts.tile_colors.size() == expected_tile_color_bytes) {
                out.append(
                    reinterpret_cast<const char*>(opts.tile_colors.data()),
                    static_cast<qsizetype>(opts.tile_colors.size()));
            } else {
                out.append(static_cast<qsizetype>(expected_tile_color_bytes), static_cast<char>(0x07U));
            }
        }

        // Tile tags
        appendCtm9BlockMarker(out, block_index);
        if (opts.tile_tags.size() == static_cast<size_t>(opts.num_tiles)) {
            out.append(
                reinterpret_cast<const char*>(opts.tile_tags.data()),
                static_cast<qsizetype>(opts.tile_tags.size()));
        } else {
            out.append(static_cast<qsizetype>(opts.num_tiles), static_cast<char>(0x00U));
        }

        // Tile names (NUL-terminated ASCII)
        appendCtm9BlockMarker(out, block_index);
        for (uint16_t t = 0U; t < opts.num_tiles; ++t) {
            if (static_cast<size_t>(t) < opts.tile_names.size()) {
                out.append(opts.tile_names[static_cast<size_t>(t)]);
            }
            out.append('\0');
        }
    }

    // Final Block: Map data
    appendCtm9BlockMarker(out, block_index);
    appendCtm9Le16(out, opts.map_width);
    appendCtm9Le16(out, opts.map_height);
    const size_t total_map_cells = static_cast<size_t>(opts.map_width)
        * static_cast<size_t>(opts.map_height);
    if (opts.map_cells.size() == total_map_cells) {
        for (const uint16_t cell : opts.map_cells) {
            appendCtm9Le16(out, cell);
        }
    } else {
        for (size_t i = 0U; i < total_map_cells; ++i) {
            appendCtm9Le16(out, 0U);
        }
    }

    return out;
}

} // namespace

class StateImportTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    // A. Real Repository Golden Corpus
    void testGoldenVChar64ExamplesCorpus();
    void testGoldenCtmV4AndV5Corpus();
    void testGoldenViceSnapshotC64AndC128Corpus();
    void testGoldenKoala10002And10003Corpus();
    void testGoldenRawBinAndPrgCorpus();

    // B. Adversarial Malformed Binary Corpus
    void testCtm4AndCtm5NumChars4096StreamAlignment();
    void testCtm5NumTiles65535HeapOverflowRegression();
    void testCtm4ZeroTileDimensionsAndEndianness();
    void testCtm5ZeroTileWidthClampAndMapCellOver255Warning();
    void testColorNibbleMasking0xFFAcrossAllImporters();
    void testVChar64InvalidHeadersAndMapDimensionOverflow();
    void testVChar64ColorModeAndVersionBoundaryRejections();
    void testVChar64V4EcmImportAndValidation();
    void testVChar64V5MultiMapImportHiResMulticolorAndEcm();
    void testVChar64V5PerCharImportAndNonDestructiveColorMaps();
    void testVChar64V5ErrorHandlingOomBombAndTruncation();
    void testVChar64V5ColorTailOomAndTruncation();
    void testLoadingSingleMapFormatResetsMultiMapState();
    void testKoalaBoundaryLengthsRejection();
    void testViceSnapshotZeroModuleLengthInfiniteLoopRegression();
    void testCtm5UnexpandedColorMode2AndClampWarnings();
    void testVChar64V5ArbitraryRoundTripAndLegacyIsolation();
    void testVChar64V5ExtHeaderAdversarialRejection();
    void testVChar64V6BitmapImportValidationAndAdversarialRejection();
    void testCtm4AndCtm5IntoReusedBitmapStateClearsScreenColorMapsAndSavesV5();

    // C. CharPad Pro CTM v9 Suite
    void testCtm9TextModesAndEcm();
    void testCtm9BitmapModesNative();
    void testCtm9ClampingAndTileNames();
    void testCtm9AdversarialAndMalformedStreams();
    void testCtm9LocalCorpusIfConfigured();
    void testCtm9DominantColorOver64DistinctColorsIn16x16BitmapTile();
    void testVChar64V6RoundTrip16x25And32x32Tiles();
    void testCtm9MetadataImportAndCtm4Ctm5MaterialExtraction();
    void testVChar64V6PerCharDefAndMetadataChunksValidationAndRejection();
    void testCtm4AndCtm5MultiCharColorMode2PerCharDef();
    void testPreAllocationEofGuardsRejectHugeTruncatedHeaders();
    void testParseViceSnapshotTruncatedSecondModuleLeavesOutputsUnchanged();
    void testViceSnapshotBoundaryAndErrorCases();
    void testRawAndPrgBoundaryAndWarningCases();
};

void StateImportTest::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    QVERIFY(QDir(QStringLiteral(SOURCE_DIR)).exists());
}

void StateImportTest::testGoldenVChar64ExamplesCorpus()
{
    const std::array<QString, 17> kFixtures = {
        QStringLiteral("examples/font_astra_2x2.vchar64proj"),
        QStringLiteral("examples/font_boulderdash_1x2.vchar64proj"),
        QStringLiteral("examples/font_broadway_2x2.vchar64proj"),
        QStringLiteral("examples/font_caren_1x2.vchar64proj"),
        QStringLiteral("examples/font_cuneiform_2x2.vchar64proj"),
        QStringLiteral("examples/font_doppel_2x2.vchar64proj"),
        QStringLiteral("examples/font_hero_atari_1x1.vchar64proj"),
        QStringLiteral("examples/font_ianmic02_2x2.vchar64proj"),
        QStringLiteral("examples/font_rambo_2x2.vchar64proj"),
        QStringLiteral("examples/font_reset04_2x3.vchar64proj"),
        QStringLiteral("examples/font_reset06_3x3.vchar64proj"),
        QStringLiteral("examples/font_reset07_2x2.vchar64proj"),
        QStringLiteral("examples/font_subchrist_chrome_2x2.vchar64proj"),
        QStringLiteral("examples/font_unknown_2x2.vchar64proj"),
        QStringLiteral("examples/game_commando_l1.vchar64proj"),
        QStringLiteral("examples/c64_loader/pvm_logo.vchar64proj"),
        QStringLiteral("tests/caren_1x2_v1.vchar64proj"),
    };

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    int idx = 0;
    for (const QString& relPath : kFixtures) {
        const QString fullPath = SourcePath(relPath);
        QVERIFY2(QFileInfo::exists(fullPath), qPrintable(fullPath));

        State loaded;
        const auto res = StateImport::loadVChar64(loaded, fullPath);
        QVERIFY2(res.isOk(), qPrintable(QStringLiteral("%1: %2").arg(relPath, res.isOk() ? QString() : res.error().detail)));

        const auto tp = loaded.tileProperties();
        QVERIFY(tp.size.width() >= 1 && tp.size.width() <= State::MAX_TILE_WIDTH);
        QVERIFY(tp.size.height() >= 1 && tp.size.height() <= State::MAX_TILE_HEIGHT);
        QVERIFY(tp.size.width() * tp.size.height() <= 256);
        QCOMPARE(loaded.getMapCount(), 1);
        QCOMPARE(loaded.getMapIndex(), 0);
        QCOMPARE(
            loaded.map().size(),
            static_cast<size_t>(loaded.mapSize().width()) * static_cast<size_t>(loaded.mapSize().height()));
        QCOMPARE(loaded.colorMaps().size(), static_cast<size_t>(1));
        QCOMPARE(loaded.colorMap().size(), loaded.map().size());
        for (const uint8_t c : loaded.colorMap()) {
            QCOMPARE(c, State::TILE_COLORS_DEFAULT);
        }
        for (const uint8_t c : loaded.tileColors()) {
            QVERIFY(c <= 0x0FU);
        }
        QCOMPARE(loaded.getUndoStack()->count(), 0);
        QVERIFY(loaded.getUndoStack()->isClean());

        // Round-trip saveVChar64 -> loadVChar64 must preserve all buffers & metadata bit-identically.
        const QString roundTripPath = tempDir.filePath(QStringLiteral("rt_%1.vchar64proj").arg(idx++));
        const auto saveRes = StateExport::saveVChar64(loaded, roundTripPath);
        QVERIFY(saveRes.isOk());

        State reloaded;
        const auto reloadRes = StateImport::loadVChar64(reloaded, roundTripPath);
        QVERIFY(reloadRes.isOk());

        QCOMPARE(reloaded.getMapCount(), loaded.getMapCount());
        QCOMPARE(reloaded.getMapIndex(), 0);
        QCOMPARE(reloaded.charset(), loaded.charset());
        QCOMPARE(reloaded.tileColors(), loaded.tileColors());
        QCOMPARE(reloaded.mapSize(), loaded.mapSize());
        QCOMPARE(reloaded.map(), loaded.map());
        QCOMPARE(reloaded.colorMaps(), loaded.colorMaps());
        QCOMPARE(reloaded.tileProperties(), loaded.tileProperties());
        QCOMPARE(reloaded.isMulticolorMode(), loaded.isMulticolorMode());
        QCOMPARE(reloaded.getForegroundColorMode(), loaded.getForegroundColorMode());
        QCOMPARE(reloaded.exportProperties(), loaded.exportProperties());
        QCOMPARE(reloaded.getKeyboardMapping(), loaded.getKeyboardMapping());
        for (int pen = 0; pen < 4; ++pen) {
            QCOMPARE(reloaded.getGlobalColorForPen(pen), loaded.getGlobalColorForPen(pen));
        }
    }
}

void StateImportTest::testGoldenCtmV4AndV5Corpus()
{
    const std::array<QString, 8> kExpandedFixtures = {
        QStringLiteral("tests/Commando L1_v4.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v4.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v5.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Parklife - 4x4_v5.ctm"),
        QStringLiteral("tests/Subchrist - Font - Chrome - 2x2_v4.ctm"),
        QStringLiteral("tests/Subchrist - Game - Cactus - 4x4_v4.ctm"),
        QStringLiteral("tests/Uridium L01 Zinc_v4.ctm"),
        QStringLiteral("tests/pvm_logo_blue_v5.ctm"),
    };

    for (const QString& relPath : kExpandedFixtures) {
        const QString fullPath = SourcePath(relPath);
        QVERIFY2(QFileInfo::exists(fullPath), qPrintable(fullPath));

        State state;
        const auto res = StateImport::loadCTM(state, fullPath);
        QVERIFY2(res.isOk(), qPrintable(QStringLiteral("%1: %2").arg(relPath, res.isOk() ? QString() : res.error().detail)));
        QCOMPARE(state.getUndoStack()->count(), 0);
        for (const uint8_t c : state.tileColors()) {
            QVERIFY(c <= 0x0FU);
        }
        QCOMPARE(
            state.map().size(),
            static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
    }

    // Verify decoded header & payload properties of Gothic Bakery 3x3_v4.ctm (25x8) and 3x3_v5.ctm (25x6).
    State gothicV4;
    State gothicV5;
    QVERIFY(StateImport::loadCTM(gothicV4, SourcePath(QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v4.ctm"))).isOk());
    QVERIFY(StateImport::loadCTM(gothicV5, SourcePath(QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v5.ctm"))).isOk());
    QCOMPARE(gothicV4.tileProperties().size, QSize(3, 3));
    QCOMPARE(gothicV5.tileProperties().size, QSize(3, 3));
    QVERIFY(gothicV4.isMulticolorMode());
    QVERIFY(gothicV5.isMulticolorMode());
    QCOMPARE(gothicV4.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(gothicV5.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(gothicV4.getGlobalColorForPen(0), 12);
    QCOMPARE(gothicV5.getGlobalColorForPen(0), 12);
    QCOMPARE(gothicV4.mapSize(), QSize(25, 8));
    QCOMPARE(gothicV5.mapSize(), QSize(25, 6));
    // Both fixtures store 252 characters (2,016 bytes), leaving trailing 32 bytes [2016..2047] zero-padded.
    for (size_t i = 2016U; i < State::CHAR_BUFFER_SIZE; ++i) {
        QCOMPARE(gothicV4.charset()[i], static_cast<uint8_t>(0U));
        QCOMPARE(gothicV5.charset()[i], static_cast<uint8_t>(0U));
    }

    // Unexpanded CTM v5 (`tests/Armalyte L1-unsuppported.ctm`, flags == 0x05) imports as Arbitrary 5x5 (194 tiles).
    {
        State armalyte;
        const auto armalyteRes = StateImport::loadCTM(
            armalyte,
            SourcePath(QStringLiteral("tests/Armalyte L1-unsuppported.ctm")));
        QVERIFY2(armalyteRes.isOk(), qPrintable(armalyteRes.isOk() ? QString() : armalyteRes.error().detail));
        QVERIFY(armalyteRes.value().warnings.isEmpty());
        QVERIFY(armalyte.isArbitraryTileLayout());
        QCOMPARE(armalyte.tileProperties().size, QSize(5, 5));
        QCOMPARE(armalyte.tileProperties().interleaved, 1);
        QCOMPARE(armalyte.maxTiles(), 194);
        QCOMPARE(armalyte.mapSize(), QSize(232, 5));
        QVERIFY(armalyte.isMulticolorMode());
        QCOMPARE(armalyte.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(armalyte.getTileCharIndex(1, 0, 4), 0);
        QCOMPARE(armalyte.getTileCharIndex(1, 1, 4), 1);
        QCOMPARE(armalyte.getTileCharIndex(1, 4, 4), 4);
        QCOMPARE(armalyte.getTileIndexFromMap(QPoint(5, 0)), 75);
    }

    // Unexpanded CTM v4 (expanded == 0) must still return UnexpandedCtmUnsupported without mutating State.
    {
        State untouched;
        const auto beforeCharset = untouched.charset();
        const auto beforeMap = untouched.map();
        QByteArray rawCtm4 = buildSyntheticCtm4(
            /*expanded=*/0U,
            /*colorMode=*/0U,
            /*vicRes=*/0U,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/15U,
            /*numTilesMinusOne=*/3U,
            /*tileWidth=*/2U,
            /*tileHeight=*/2U,
            /*mapWidth=*/4U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0x11U,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x05U,
            /*mapFill=*/0x01U);
        QBuffer buf(&rawCtm4);
        const auto unexpandedRes = StateImport::loadCTM(untouched, buf);
        QVERIFY(!unexpandedRes.isOk());
        QCOMPARE(unexpandedRes.error().code, vchar64::ErrorCode::UnexpandedCtmUnsupported);
        QCOMPARE(untouched.charset(), beforeCharset);
        QCOMPARE(untouched.map(), beforeMap);
        QCOMPARE(untouched.getUndoStack()->count(), 0);
    }
}

void StateImportTest::testGoldenViceSnapshotC64AndC128Corpus()
{
    const std::array<QString, 7> kSnapshots = {
        QStringLiteral("tests/bluemax.vsf"),
        QStringLiteral("tests/boulder_dash.vsf"),
        QStringLiteral("tests/rambo.vsf"),
        QStringLiteral("tests/seuck_game.vsf"),
        QStringLiteral("tests/super-mario-vice3.6.vsf"),
        QStringLiteral("tests/world_cup_carnival.vsf"),
        QStringLiteral("tests/the_race_128_vice3.vsf"),
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> colorRam { };
    std::array<uint8_t, 64> vicRegs { };

    for (const QString& relPath : kSnapshots) {
        const QString fullPath = SourcePath(relPath);
        QVERIFY2(QFileInfo::exists(fullPath), qPrintable(fullPath));

        ram64k->fill(0U);
        colorRam.fill(0xFFU);
        vicRegs.fill(0U);
        uint16_t charsetAddr = 0xFFFFU;
        uint16_t screenAddr = 0xFFFFU;

        const auto res = StateImport::parseVICESnapshot(
            fullPath,
            ram64k->data(),
            &charsetAddr,
            &screenAddr,
            colorRam.data(),
            vicRegs.data());
        QVERIFY2(res.isOk(), qPrintable(QStringLiteral("%1: %2").arg(relPath, res.isOk() ? QString() : res.error().detail)));

        const bool hasNonZeroRam = std::any_of(
            ram64k->begin(),
            ram64k->end(),
            [](uint8_t b) { return b != 0U; });
        QVERIFY(hasNonZeroRam);
        QCOMPARE(charsetAddr % 2048U, 0U);
        QCOMPARE(screenAddr % 1024U, 0U);
        for (const uint8_t nibble : colorRam) {
            QVERIFY(nibble <= 0x0FU);
        }

        if (relPath.endsWith(QStringLiteral("seuck_game.vsf"))) {
            QCOMPARE(charsetAddr, static_cast<uint16_t>(0xF800U));
            QCOMPARE(screenAddr, static_cast<uint16_t>(0xEC00U));
        }
    }
}

void StateImportTest::testGoldenKoala10002And10003Corpus()
{
    const std::array<QString, 6> kKoala10003 = {
        QStringLiteral("tests/athena-tob.koa"),
        QStringLiteral("tests/bcs_quest_for_tires.koa"),
        QStringLiteral("tests/creature.koa"),
        QStringLiteral("tests/pvm_logo_blue.koa"),
        QStringLiteral("tests/rambo-title.koa"),
        QStringLiteral("tests/the-muni-race.kla"),
    };

    const std::array<QString, 3> kKoala10002 = {
        QStringLiteral("tests/pvm_logo_gray.koa"),
        QStringLiteral("tests/pvm_logo_green.koa"),
        QStringLiteral("tests/pvm_logo_pink.koa"),
    };

    for (const QString& relPath : kKoala10003) {
        const QString fullPath = SourcePath(relPath);
        QFile rawFile(fullPath);
        QVERIFY(rawFile.open(QIODevice::ReadOnly));
        const QByteArray rawBytes = rawFile.readAll();
        QCOMPARE(rawBytes.size(), static_cast<qsizetype>(10003));

        const auto res = StateImport::loadKoala(fullPath);
        QVERIFY2(res.isOk(), qPrintable(relPath));
        const auto& koa = res.value();
        QCOMPARE(koa.backgroundColor, static_cast<uint8_t>(static_cast<uint8_t>(rawBytes[10002]) & 0x0FU));
        for (const uint8_t c : koa.colorRam) {
            QVERIFY(c <= 0x0FU);
        }
    }

    for (const QString& relPath : kKoala10002) {
        const QString fullPath = SourcePath(relPath);
        QCOMPARE(QFileInfo(fullPath).size(), 10002LL);

        const auto res = StateImport::loadKoala(fullPath);
        QVERIFY2(res.isOk(), qPrintable(relPath));
        QCOMPARE(res.value().backgroundColor, static_cast<uint8_t>(0U));
        for (const uint8_t c : res.value().colorRam) {
            QVERIFY(c <= 0x0FU);
        }
    }
}

void StateImportTest::testGoldenRawBinAndPrgCorpus()
{
    // 1. 2,048-byte C64 ROM charsets
    for (const QString& relBin : {
             QStringLiteral("src/res/c64-chargen-uppercase.bin"),
             QStringLiteral("src/res/c64-chargen-lowercase.bin") }) {
        const QString fullPath = SourcePath(relBin);
        QFile f(fullPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray expected = f.readAll();
        QCOMPARE(expected.size(), static_cast<qsizetype>(State::CHAR_BUFFER_SIZE));

        State state;
        const auto res = StateImport::loadRaw(state, fullPath);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().bytesRead, 2048LL);
        QVERIFY(std::memcmp(state.charset().data(), expected.constData(), State::CHAR_BUFFER_SIZE) == 0);
    }

    // 2. Short PRG: tests/issue_24.PRG (482 bytes = 2-byte address + 480-byte payload, trailing 1,568 bytes zeroed!)
    {
        const QString prgPath = SourcePath(QStringLiteral("tests/issue_24.PRG"));
        QFile f(prgPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray raw = f.readAll();
        QCOMPARE(raw.size(), static_cast<qsizetype>(482));

        State state;
        State::CharsetBuffer dirty(static_cast<size_t>(State::CHAR_BUFFER_SIZE), static_cast<uint8_t>(0xFEU));
        state.setCharsetBytes(dirty.data(), dirty.size());

        quint16 addr = 0;
        const auto res = StateImport::loadPRG(state, prgPath, &addr);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().bytesRead, 480LL);
        QCOMPARE(
            addr,
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(raw.constData())));
        QVERIFY(std::memcmp(state.charset().data(), raw.constData() + 2, 480U) == 0);
        for (size_t i = 480U; i < State::CHAR_BUFFER_SIZE; ++i) {
            QCOMPARE(state.charset()[i], static_cast<uint8_t>(0U));
        }
    }

    // 3. Oversized PRG: examples/c64_loader/loader.prg (3,455 bytes -> clamps cleanly to 2,048 bytes with warning)
    {
        const QString prgPath = SourcePath(QStringLiteral("examples/c64_loader/loader.prg"));
        State state;
        quint16 addr = 0;
        const auto res = StateImport::loadPRG(state, prgPath, &addr);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().bytesRead, 2048LL);
        QVERIFY(!res.value().warnings.isEmpty());
    }
}

void StateImportTest::testCtm4AndCtm5NumChars4096StreamAlignment()
{
    // CTM v4: num_chars - 1 = 4095 (4,096 chars = 32,768B: first 2,048B = 0xA5, excess 30,720B = 0xEE),
    // color_mode = 2 attributes = 0xF3 (4,096B), 4x2 map = 0x42.
    {
        QByteArray payload = buildSyntheticCtm4(
            /*expanded=*/1U,
            /*colorMode=*/2U,
            /*vicRes=*/1U,
            { 1U, 2U, 3U, 4U },
            /*numCharsMinusOne=*/4095U,
            /*numTilesMinusOne=*/7U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/4U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0xA5U,
            /*excessCharFill=*/0xEEU,
            /*attrFill=*/0xF3U,
            /*mapFill=*/0x42U);

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.size() >= 2);

        for (const uint8_t b : state.charset()) {
            QCOMPARE(b, static_cast<uint8_t>(0xA5U));
        }
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x03U)); // 0xF3 & 0x0F (NOT 0xEE & 0x0F!)
        }
        QCOMPARE(state.mapSize(), QSize(4, 2));
        for (const uint16_t m : state.map()) {
            QCOMPARE(m, static_cast<uint16_t>(0x42U));
        }
    }

    // CTM v5: same 4,096-char excess stream alignment check with 16-bit LE map cells = 0x0042.
    {
        QByteArray payload = buildSyntheticCtm5(
            /*flags=*/0x03U, // Tile System + Expanded
            /*colorMode=*/2U,
            { 1U, 2U, 3U, 4U },
            /*numCharsMinusOne=*/4095U,
            /*numTilesMinusOne=*/7U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/4U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0xA5U,
            /*excessCharFill=*/0xEEU,
            /*attrFill=*/0xF3U,
            std::vector<uint16_t>(8U, 0x0042U));

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.size() >= 2);

        for (const uint8_t b : state.charset()) {
            QCOMPARE(b, static_cast<uint8_t>(0xA5U));
        }
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x03U));
        }
        QCOMPARE(state.mapSize(), QSize(4, 2));
        for (const uint16_t m : state.map()) {
            QCOMPARE(m, static_cast<uint16_t>(0x42U));
        }
    }
}

void StateImportTest::testCtm5NumTiles65535HeapOverflowRegression()
{
    const std::vector<uint16_t> kMap2x2 = { 0x0001U, 0x0002U, 0x0003U, 0x0004U };
    const State::MapBuffer kExpectedMap = { 1U, 2U, 3U, 4U };

    // Case 1: color_mode = 1 (Per-Tile) with num_tiles - 1 = 65534 (65,535 tiles) AND 0xFFFF (65,536 tiles)
    for (const uint16_t numTilesMinusOne : { static_cast<uint16_t>(65534U), static_cast<uint16_t>(0xFFFFU) }) {
        QByteArray payload = buildSyntheticCtm5(
            /*flags=*/0x03U,
            /*colorMode=*/1U,
            { 0U, 5U, 7U, 11U },
            /*numCharsMinusOne=*/255U,
            numTilesMinusOne,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/2U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0x11U,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0xFAU,
            kMap2x2);

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(res.isOk());
        QVERIFY(!res.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x0AU));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
        QCOMPARE(state.map(), kExpectedMap);
    }

    // Case 2: color_mode = 2 (Per-Char) with num_chars - 1 = 0xFFFF (65,536 chars & attributes!)
    {
        QByteArray payload = buildSyntheticCtm5(
            /*flags=*/0x03U,
            /*colorMode=*/2U,
            { 0U, 5U, 7U, 11U },
            /*numCharsMinusOne=*/0xFFFFU,
            /*numTilesMinusOne=*/255U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/2U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0x22U,
            /*excessCharFill=*/0x99U,
            /*attrFill=*/0xFAU,
            kMap2x2);

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(res.isOk());
        QVERIFY(res.value().warnings.size() >= 2);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x0AU));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
        QCOMPARE(state.map(), kExpectedMap);
    }
}

void StateImportTest::testCtm4ZeroTileDimensionsAndEndianness()
{
    // (A) tw = 0, th = 2; (B) tw = 2, th = 0; (C) tw = MAX_TILE_WIDTH + 1 (33), th = 16 -> ErrorCode::InvalidDimensions, zero divide-by-zero!
    const std::array<std::pair<uint8_t, uint8_t>, 3> kInvalidTileDims = { {
        { 0U, 2U },
        { 2U, 0U },
        { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 16U },
    } };

    for (const auto [tw, th] : kInvalidTileDims) {
        QByteArray payload = buildSyntheticCtm4(
            /*expanded=*/1U,
            /*colorMode=*/0U,
            /*vicRes=*/0U,
            { 1U, 2U, 3U, 4U },
            /*numCharsMinusOne=*/3U,
            /*numTilesMinusOne=*/3U,
            tw,
            th,
            /*mapWidth=*/4U,
            /*mapHeight=*/4U,
            0x33U,
            0x00U,
            0x01U,
            0x00U);

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getUndoStack()->count(), 0);
    }

    // (D) Valid 24-byte CTM4 header with 256 chars (0x00FF LE), 256 tiles (0xFF), 40x25 map (0x0028 x 0x0019 LE)
    {
        QByteArray payload = buildSyntheticCtm4(
            /*expanded=*/1U,
            /*colorMode=*/1U,
            /*vicRes=*/1U,
            { 6U, 7U, 8U, 9U },
            /*numCharsMinusOne=*/0x00FFU,
            /*numTilesMinusOne=*/0xFFU,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/40U,
            /*mapHeight=*/25U,
            /*first256CharFill=*/0x7EU,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x0CU,
            /*mapFill=*/0x19U);

        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(res.isOk());
        QCOMPARE(state.mapSize(), QSize(40, 25));
        QCOMPARE(state.map().size(), static_cast<size_t>(1000));
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x7EU));
        QCOMPARE(state.tileColors()[255], static_cast<uint8_t>(0x0CU));
        QCOMPARE(state.getUndoStack()->count(), 0);
    }
}

void StateImportTest::testCtm5ZeroTileWidthClampAndMapCellOver255Warning()
{
    // flags = 0x02 (Tile System disabled = bit 0 is 0, Expanded = bit 1 is 1),
    // tile_width = 0, tile_height = 0, map 3x1 with 16-bit LE cells {7, 298 (0x012A), 1023 (0x03FF)}.
    QByteArray payload = buildSyntheticCtm5(
        /*flags=*/0x02U,
        /*colorMode=*/0U,
        { 1U, 2U, 3U, 4U },
        /*numCharsMinusOne=*/15U,
        /*numTilesMinusOne=*/15U,
        /*tileWidth=*/0U,
        /*tileHeight=*/0U,
        /*mapWidth=*/3U,
        /*mapHeight=*/1U,
        /*first256CharFill=*/0x5AU,
        /*excessCharFill=*/0x00U,
        /*attrFill=*/0x01U,
        { 7U, 298U, 1023U });

    QBuffer buf(&payload);
    State state;
    const auto res = StateImport::loadCTM(state, buf);
    QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));

    QCOMPARE(state.tileProperties().size, QSize(1, 1));
    QCOMPARE(state.mapSize(), QSize(3, 1));
    const State::MapBuffer expectedMap = { 7U, 0x2AU, 0xFFU };
    QCOMPARE(state.map(), expectedMap);
    QVERIFY(!res.value().warnings.isEmpty());
}

void StateImportTest::testColorNibbleMasking0xFFAcrossAllImporters()
{
    const std::array<uint8_t, 4> kDirtyColors = { 0xFFU, 0x8EU, 0xF0U, 0xFD };

    auto verifyStateColorsBounded = [](const State& st) {
        for (int pen = 0; pen < 4; ++pen) {
            const int c = st.getGlobalColorForPen(pen);
            QVERIFY(c >= 0 && c <= 15);
            QVERIFY(Palette::getColor(c).isValid());
        }
        for (const uint8_t tc : st.tileColors()) {
            QVERIFY(tc <= 0x0FU);
            QVERIFY(Palette::getColor(static_cast<int>(tc)).isValid());
        }
    };

    // 1. VChar64 v3 with 0xFF / 0x8E / 0xF0 colors & tileColors
    {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 3U;
        for (size_t i = 0; i < 4U; ++i) {
            hdr.colors[i] = kDirtyColors[i];
        }
        hdr.vic_res = 1U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 1U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x11');
        raw.append(256, static_cast<char>(0x8EU));
        raw.append(4, '\x00');

        QBuffer buf(&raw);
        State st;
        QVERIFY(StateImport::loadVChar64(st, buf).isOk());
        verifyStateColorsBounded(st);
        QCOMPARE(st.getGlobalColorForPen(0), 0x0F);
        QCOMPARE(st.getGlobalColorForPen(1), 0x0E);
        QCOMPARE(st.getGlobalColorForPen(2), 0x00);
        QCOMPARE(st.tileColors()[0], static_cast<uint8_t>(0x0EU));
    }

    // 2. CTM4
    {
        QByteArray raw = buildSyntheticCtm4(
            1U, 1U, 1U, kDirtyColors, 15U, 15U, 1U, 1U, 2U, 2U, 0x00U, 0x00U, 0xFFU, 0x00U);
        QBuffer buf(&raw);
        State st;
        QVERIFY(StateImport::loadCTM(st, buf).isOk());
        verifyStateColorsBounded(st);
        QCOMPARE(st.tileColors()[0], static_cast<uint8_t>(0x0FU));
    }

    // 3. CTM5
    {
        QByteArray raw = buildSyntheticCtm5(
            0x03U, 1U, kDirtyColors, 15U, 15U, 1U, 1U, 2U, 2U, 0x00U, 0x00U, 0x8EU, { 0U, 0U, 0U, 0U });
        QBuffer buf(&raw);
        State st;
        QVERIFY(StateImport::loadCTM(st, buf).isOk());
        verifyStateColorsBounded(st);
        QCOMPARE(st.tileColors()[0], static_cast<uint8_t>(0x0EU));
    }

    // 4. Koala (10,003 bytes with 0xFF Color RAM & 0x8E background byte)
    {
        QByteArray raw(10003, '\x00');
        std::memset(raw.data() + 2 + 8000 + 1000, 0xFF, 1000U);
        raw[10002] = static_cast<char>(0x8EU);

        QBuffer buf(&raw);
        const auto res = StateImport::loadKoala(buf);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().backgroundColor, static_cast<uint8_t>(0x0EU));
        for (const uint8_t c : res.value().colorRam) {
            QCOMPARE(c, static_cast<uint8_t>(0x0FU));
        }
    }

    // 5. VChar64 v5 with 0xFF / 0x8E / 0xF0 / 0xFD dirty high nibbles in _colorMaps
    {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        for (size_t i = 0; i < 4U; ++i) {
            hdr.colors[i] = kDirtyColors[i];
        }
        hdr.vic_res = 0U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);
        hdr.bg_color_3 = 0xABU;
        hdr.num_maps = 1U;

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x11');
        raw.append(256, static_cast<char>(0x8EU));
        raw.append(4, '\x01'); // tile map
        for (const uint8_t dirty : kDirtyColors) {
            raw.append(static_cast<char>(dirty)); // color map
        }

        QBuffer buf(&raw);
        State st;
        QVERIFY(StateImport::loadVChar64(st, buf).isOk());
        verifyStateColorsBounded(st);
        QCOMPARE(st.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        const std::vector<uint8_t> expectedColorMap = { 0x0FU, 0x0EU, 0x00U, 0x0DU };
        QCOMPARE(st.colorMap(), expectedColorMap);
    }
}

void StateImportTest::testVChar64InvalidHeadersAndMapDimensionOverflow()
{
    auto makeBaseHeader = []() {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 3U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 0U;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(4U);
        return hdr;
    };

    auto runExpectErr = [](QByteArray payload, vchar64::ErrorCode expectedCode) {
        QBuffer buf(&payload);
        State st;
        const auto beforeMapSize = st.mapSize();
        const auto res = StateImport::loadVChar64(st, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, expectedCode);
        QCOMPARE(st.mapSize(), beforeMapSize);
        QCOMPARE(
            st.map().size(),
            static_cast<size_t>(st.mapSize().width()) * static_cast<size_t>(st.mapSize().height()));
    };

    // 1. < 32 bytes -> FileTooSmall
    runExpectErr(QByteArray(16, 'V'), vchar64::ErrorCode::FileTooSmall);

    // 2. Bad magic "XChar" -> InvalidMagic
    {
        auto hdr = makeBaseHeader();
        hdr.id[0] = 'X';
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        runExpectErr(raw, vchar64::ErrorCode::InvalidMagic);
    }

    // 3. Unsupported version 0 and 7 -> UnsupportedVersion (v1..v6 are valid)
    for (const uint8_t ver : { static_cast<uint8_t>(0U), static_cast<uint8_t>(7U) }) {
        auto hdr = makeBaseHeader();
        hdr.version = ver;
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        runExpectErr(raw, vchar64::ErrorCode::UnsupportedVersion);
    }

    // 4. Invalid tile_width = 0 or MAX_TILE_WIDTH + 1 (33) and tile_height = MAX_TILE_HEIGHT + 1 (33) -> InvalidDimensions
    for (const uint8_t tw : { static_cast<uint8_t>(0U), static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1) }) {
        auto hdr = makeBaseHeader();
        hdr.tile_width = tw;
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        runExpectErr(raw, vchar64::ErrorCode::InvalidDimensions);
    }
    {
        auto hdr = makeBaseHeader();
        hdr.tile_height = static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        runExpectErr(raw, vchar64::ErrorCode::InvalidDimensions);
    }

    // 5. Map dimension > kMaxMapDim (5000 > 4096) -> InvalidDimensions (without 4 GiB allocation!)
    {
        auto hdr = makeBaseHeader();
        hdr.map_width = qToLittleEndian<quint16>(5000U);
        hdr.map_height = qToLittleEndian<quint16>(5000U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x00');
        runExpectErr(raw, vchar64::ErrorCode::InvalidDimensions);
    }

    // 6. Truncated map body (EOF mid-map) -> FileReadFailed
    {
        auto hdr = makeBaseHeader();
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x00'); // charset
        raw.append(256, '\x0B'); // tile colors
        raw.append(8, '\x20'); // only 8 of 16 map bytes!
        runExpectErr(raw, vchar64::ErrorCode::FileReadFailed);
    }
}

void StateImportTest::testVChar64ColorModeAndVersionBoundaryRejections()
{
    const auto seedMultiMapPerCharState = [](State& state) {
        std::vector<State::MapBuffer> maps = {
            State::MapBuffer(6U, 0x12U),
            State::MapBuffer(6U, 0x34U),
        };
        std::vector<State::ColorMapBuffer> colorMaps = {
            State::ColorMapBuffer(6U, 0x03U),
            State::ColorMapBuffer(6U, 0x09U),
        };
        QVERIFY(state.replaceMaps(QSize(3, 2), std::move(maps), std::move(colorMaps)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto verifySeededUntouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapSize(), QSize(3, 2));
        QCOMPARE(state.mapAt(0), State::MapBuffer(6U, 0x12U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(6U, 0x34U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(6U, 0x03U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(6U, 0x09U));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    };

    // 1. version == 7 -> UnsupportedVersion
    {
        State state;
        seedMultiMapPerCharState(state);
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 7U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.num_maps = 1U;
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::UnsupportedVersion);
        verifySeededUntouched(state);
    }

    // 2. color_mode == 2 rejected with HeaderOutOfBounds on v2, v3, v4
    for (const uint8_t ver : { static_cast<uint8_t>(2U), static_cast<uint8_t>(3U), static_cast<uint8_t>(4U) }) {
        State state;
        seedMultiMapPerCharState(state);
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = ver;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 2U;
        hdr.map_width = qToLittleEndian<quint16>(3U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x00');
        raw.append(256, '\x0B');
        raw.append(6, '\x20');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeededUntouched(state);
    }

    // 3. v1 ignores byte 16 (color_mode) just like legacy v1 files (e.g. caren_1x2_v1.vchar64proj has 0x33)
    {
        State state;
        seedMultiMapPerCharState(state);
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 1U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 2U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x1A');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(res.isOk());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        for (const uint8_t c : state.colorMap()) {
            QCOMPARE(c, State::TILE_COLORS_DEFAULT);
        }
    }

    // 4. v5 rejects color_mode >= 3 (3U, 255U) with HeaderOutOfBounds
    for (const uint8_t badColorMode : { static_cast<uint8_t>(3U), static_cast<uint8_t>(255U) }) {
        State state;
        seedMultiMapPerCharState(state);
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = badColorMode;
        hdr.map_width = qToLittleEndian<quint16>(3U);
        hdr.map_height = qToLittleEndian<quint16>(2U);
        hdr.num_maps = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, static_cast<char>(0x0BU));
        raw.append(12, '\x20');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeededUntouched(state);
    }
}

void StateImportTest::testVChar64V4EcmImportAndValidation()
{
    auto buildV4Payload = [](uint8_t version, uint8_t vicRes, uint8_t bgColor3) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = version;
        hdr.colors[0] = 1U;
        hdr.colors[1] = 2U;
        hdr.colors[2] = 5U;
        hdr.colors[3] = 14U;
        hdr.vic_res = vicRes;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 1U;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(4U);
        hdr.address_charset = qToLittleEndian<quint16>(0x3000U);
        hdr.address_map = qToLittleEndian<quint16>(0x4000U);
        hdr.address_attribs = qToLittleEndian<quint16>(0xD800U);
        hdr.export_features = State::EXPORT_FEATURE_ALL;
        hdr.export_format = static_cast<uint8_t>(State::EXPORT_FORMAT_ASM);
        hdr.keyboard_mapping = static_cast<uint8_t>(State::KEYBOARD_MAPPING_ATARI8);
        hdr.bg_color_3 = bgColor3;
        hdr.num_maps = 0U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        for (unsigned int i = 0; i < 2048U; ++i) {
            raw.append(static_cast<char>(static_cast<uint8_t>((i * 19U + 3U) & 0xFFU)));
        }
        raw.append(256, '\x07');
        raw.append(16, '\x41');
        return raw;
    };

    // 1. Valid v4 ECM payload with bg_color_3 = 0x2D (masked to 13) and v3+ metadata restored.
    {
        QByteArray payload = buildV4Payload(4U, 2U, 0x2DU);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.isExtendedColorMode());
        QVERIFY(!state.isMulticolorMode());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 13);
        QCOMPARE(state.exportProperties().addresses[0], static_cast<uint16_t>(0x3000U));
        QCOMPARE(state.exportProperties().addresses[1], static_cast<uint16_t>(0x4000U));
        QCOMPARE(state.exportProperties().addresses[2], static_cast<uint16_t>(0xD800U));
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_ALL));
        QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_ASM);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        // Non-destructive 2,048-byte charset storage: bytes 512..2047 preserved.
        QCOMPARE(state.charset()[512], static_cast<uint8_t>((512U * 19U + 3U) & 0xFFU));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>((2047U * 19U + 3U) & 0xFFU));
    }

    // 1b. v4 preserves EXPORT_FEATURE_ECM_FULL_CHARSET (bit 3) and strips bit 4,
    //     whereas v3 strips bits 3 and 4 to EXPORT_FEATURE_ALL.
    {
        QByteArray v4Full = buildV4Payload(4U, 2U, 0x0DU);
        v4Full[27] = static_cast<char>(State::EXPORT_FEATURE_V6_VALID_MASK);
        QBuffer v4Buf(&v4Full);
        State v4State;
        QVERIFY(StateImport::loadVChar64(v4State, v4Buf).isOk());
        QCOMPARE(v4State.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V4_VALID_MASK));

        QByteArray v3Masked = buildV4Payload(3U, 0U, 0x00U);
        v3Masked[27] = static_cast<char>(State::EXPORT_FEATURE_V6_VALID_MASK);
        QBuffer v3Buf(&v3Masked);
        State v3State;
        QVERIFY(StateImport::loadVChar64(v3State, v3Buf).isOk());
        QCOMPARE(v3State.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_ALL));
    }

    // 2. vic_res > 2 in v4 -> HeaderOutOfBounds, preserving prior state transactionally.
    {
        QByteArray payload = buildV4Payload(4U, 3U, 7U);
        QBuffer buf(&payload);
        State state;
        QVERIFY(state.replaceMap(QSize(6, 5), State::MapBuffer(30U, uint16_t { 0x20U })));
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 9U);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QCOMPARE(state.mapSize(), QSize(6, 5));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
    }

    // 3. Loading v3, CTM4, and CTM5 resets PEN_BACKGROUND3 to 6U and exits ECM.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);

        // v3 with garbage in byte 30 must still reset PEN_BACKGROUND3 to 6U.
        QByteArray v3Payload = buildV4Payload(3U, 0U, 0x09U);
        QBuffer v3Buf(&v3Payload);
        QVERIFY(StateImport::loadVChar64(state, v3Buf).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);
        QByteArray ctm4Payload = buildSyntheticCtm4(
            1U, 0U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, 0x00U);
        QBuffer ctm4Buf(&ctm4Payload);
        QVERIFY(StateImport::loadCTM(state, ctm4Buf).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);
        QByteArray ctm5Payload = buildSyntheticCtm5(
            0x03U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, { 0U, 0U, 0U, 0U });
        QBuffer ctm5Buf(&ctm5Payload);
        QVERIFY(StateImport::loadCTM(state, ctm5Buf).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    }

    // 4. VICE .vsf snapshot extraction of $D011 (0x5B), $D016 (0x08), and $D024 (0x0A).
    {
        StateImport::VICESnapshotHeader hdr { };
        static constexpr char kMagic[19] = {
            'V', 'I', 'C', 'E', ' ', 'S', 'n', 'a', 'p', 's', 'h', 'o', 't', ' ', 'F', 'i', 'l', 'e', '\032'
        };
        std::memcpy(hdr.id, kMagic, sizeof(kMagic));
        hdr.major = 1U;
        hdr.minor = 1U;
        std::memcpy(hdr.machine, "C64", 4);

        QByteArray snap;
        snap.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));

        auto appendMod = [&](const char* name, const void* payloadPtr, size_t payloadBytes) {
            StateImport::VICESnapshotModule mod { };
            std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1U);
            mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payloadBytes));
            snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
            snap.append(static_cast<const char*>(payloadPtr), static_cast<qsizetype>(payloadBytes));
        };

        auto c64mem = std::make_unique<StateImport::VICESnapshotC64Mem>();
        std::memset(c64mem.get(), 0, sizeof(*c64mem));
        appendMod("C64MEM", c64mem.get(), sizeof(*c64mem));

        StateImport::VICESnapshotCIA2 cia2 { };
        cia2.ora = 0x03U;
        appendMod("CIA2", &cia2, sizeof(cia2));

        StateImport::VICESnapshotVICII vic2 { };
        vic2.registers[0x11] = 0x5BU;
        vic2.registers[0x16] = 0x08U;
        vic2.registers[0x18] = 0x14U;
        vic2.registers[0x24] = 0x0AU;
        appendMod("VIC-II", &vic2, sizeof(vic2));

        auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
        std::array<uint8_t, 1024> colorRam { };
        std::array<uint8_t, 64> vicRegs { };
        uint16_t charsetAddr = 0U;
        uint16_t screenAddr = 0U;

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf,
            ram64k->data(),
            &charsetAddr,
            &screenAddr,
            colorRam.data(),
            vicRegs.data());
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(vicRegs[0x11], static_cast<uint8_t>(0x5BU));
        QCOMPARE(vicRegs[0x16], static_cast<uint8_t>(0x08U));
        QCOMPARE(vicRegs[0x24], static_cast<uint8_t>(0x0AU));
    }
}

void StateImportTest::testVChar64V5MultiMapImportHiResMulticolorAndEcm()
{
    auto buildV5Payload = [](
                              uint8_t vicRes,
                              uint8_t colorMode,
                              uint8_t bgColor3,
                              uint8_t exportFeatures,
                              uint8_t numMaps) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.colors[0] = 0U;
        hdr.colors[1] = 1U;
        hdr.colors[2] = 2U;
        hdr.colors[3] = 3U;
        hdr.vic_res = vicRes;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = colorMode;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(3U);
        hdr.address_charset = qToLittleEndian<quint16>(0x2000U);
        hdr.address_map = qToLittleEndian<quint16>(0x4000U);
        hdr.address_attribs = qToLittleEndian<quint16>(0xD800U);
        hdr.export_features = exportFeatures;
        hdr.export_format = static_cast<uint8_t>(State::EXPORT_FORMAT_ASM);
        hdr.keyboard_mapping = static_cast<uint8_t>(State::KEYBOARD_MAPPING_C64);
        hdr.bg_color_3 = bgColor3;
        hdr.num_maps = numMaps;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        for (unsigned int i = 0; i < 2048U; ++i) {
            raw.append(static_cast<char>(static_cast<uint8_t>((i * 23U + 5U) & 0xFFU)));
        }
        raw.append(256, '\x05');
        for (uint8_t mapIdx = 0U; mapIdx < numMaps; ++mapIdx) {
            for (int cell = 0; cell < 12; ++cell) {
                raw.append(static_cast<char>(static_cast<uint8_t>((mapIdx * 0x30U) + static_cast<uint8_t>(cell))));
            }
        }
        for (uint8_t mapIdx = 0U; mapIdx < numMaps; ++mapIdx) {
            for (int cell = 0; cell < 12; ++cell) {
                // Include high-nibble dirt on odd cells to verify & 0x0FU masking.
                const uint8_t nibble = static_cast<uint8_t>((static_cast<unsigned int>(mapIdx) * 5U + static_cast<unsigned int>(cell)) & 0x0FU);
                const uint8_t encoded = ((cell % 2) == 1) ? static_cast<uint8_t>(0xA0U | nibble) : nibble;
                raw.append(static_cast<char>(encoded));
            }
        }
        return raw;
    };

    const auto verifyMapsMatch = [](const State& state) {
        QCOMPARE(state.getMapCount(), 3);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(3));
        for (int mapIdx = 0; mapIdx < 3; ++mapIdx) {
            const State::MapBuffer& buf = state.mapAt(mapIdx);
            const State::ColorMapBuffer& colorBuf = state.colorMapAt(mapIdx);
            QCOMPARE(buf.size(), static_cast<size_t>(12));
            QCOMPARE(colorBuf.size(), static_cast<size_t>(12));
            for (size_t cell = 0; cell < 12U; ++cell) {
                QCOMPARE(
                    buf[cell],
                    static_cast<uint16_t>(static_cast<unsigned int>(mapIdx) * 0x30U + static_cast<unsigned int>(cell)));
                QCOMPARE(
                    colorBuf[cell],
                    static_cast<uint8_t>((static_cast<unsigned int>(mapIdx) * 5U + static_cast<unsigned int>(cell)) & 0x0FU));
            }
        }
    };

    // Case A: Hi-Res + EXPORT_FEATURE_CURRENT_MAP_ONLY (bit 4)
    {
        QByteArray payload = buildV5Payload(
            0U,
            1U,
            6U,
            static_cast<uint8_t>(State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CURRENT_MAP_ONLY),
            3U);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(
            state.exportProperties().features,
            static_cast<uint16_t>(State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CURRENT_MAP_ONLY));
        verifyMapsMatch(state);
    }

    // Case B: Multicolor (vic_res = 1)
    {
        QByteArray payload = buildV5Payload(1U, 1U, 6U, State::EXPORT_FEATURE_ALL, 3U);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(res.isOk());
        QVERIFY(state.isMulticolorMode());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        verifyMapsMatch(state);
    }

    // Case C: ECM (vic_res = 2, bg_color_3 = 0x29 -> 9, EXPORT_FEATURE_V5_VALID_MASK)
    {
        QByteArray payload = buildV5Payload(2U, 1U, 0x29U, State::EXPORT_FEATURE_V5_VALID_MASK, 3U);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(res.isOk());
        QVERIFY(state.isExtendedColorMode());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
        QCOMPARE(state.charset()[512], static_cast<uint8_t>((512U * 23U + 5U) & 0xFFU));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>((2047U * 23U + 5U) & 0xFFU));
        verifyMapsMatch(state);
    }

    // Legacy v1-v4 non-zero garbage in byte 31 (0xFF) MUST be ignored, load 1 map,
    // and initialize _colorMaps to TILE_COLORS_DEFAULT.
    for (const uint8_t legacyVer : {
             static_cast<uint8_t>(1U),
             static_cast<uint8_t>(2U),
             static_cast<uint8_t>(3U),
             static_cast<uint8_t>(4U) }) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = legacyVer;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(3U);
        hdr.num_maps = 0xFFU;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x11');
        if (legacyVer >= 2U) {
            raw.append(256, '\x04');
            raw.append(12, '\x2A');
        }

        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(
            res.isOk(),
            qPrintable(QStringLiteral("v%1 failed: %2").arg(legacyVer).arg(res.isOk() ? QString() : res.error().detail)));
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        for (const uint8_t c : state.colorMapAt(0)) {
            QCOMPARE(c, State::TILE_COLORS_DEFAULT);
        }
        if (legacyVer >= 2U) {
            QCOMPARE(state.mapSize(), QSize(4, 3));
            QCOMPARE(state.mapAt(0)[0], static_cast<uint16_t>(0x2AU));
        }
    }
}

void StateImportTest::testVChar64V5PerCharImportAndNonDestructiveColorMaps()
{
    const auto makePayload = [](uint8_t vicRes, uint8_t colorMode, uint8_t bgColor3, uint8_t exportFeatures) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.colors[0] = 0U;
        hdr.colors[1] = 1U;
        hdr.colors[2] = 2U;
        hdr.colors[3] = 3U;
        hdr.vic_res = vicRes;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = colorMode;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(3U);
        hdr.export_features = exportFeatures;
        hdr.bg_color_3 = bgColor3;
        hdr.num_maps = 3U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x42');
        raw.append(256, '\x0B');
        for (int m = 0; m < 3; ++m) {
            for (int c = 0; c < 12; ++c) {
                raw.append(static_cast<char>(static_cast<uint8_t>(m * 16 + c)));
            }
        }
        // Color maps with high-nibble dirt on specific entries (0xFF -> 0x0F, 0x8E -> 0x0E, 0xF0 -> 0x00)
        for (int m = 0; m < 3; ++m) {
            for (int c = 0; c < 12; ++c) {
                if (m == 0 && c == 0) {
                    raw.append(static_cast<char>(0xFFU));
                } else if (m == 0 && c == 1) {
                    raw.append(static_cast<char>(0x8EU));
                } else if (m == 0 && c == 2) {
                    raw.append(static_cast<char>(0xF0U));
                } else {
                    raw.append(static_cast<char>(static_cast<uint8_t>(0x03U + static_cast<unsigned int>((m * 3 + c) % 12))));
                }
            }
        }
        return raw;
    };

    const std::vector<State::ColorMapBuffer> kExpectedColorMaps = {
        { 0x0FU, 0x0EU, 0x00U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU },
        { 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x03U, 0x04U, 0x05U },
        { 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U },
    };

    // 1. color_mode = 2 (FOREGROUND_COLOR_PER_CHAR) across Hi-Res, Multicolor, ECM
    for (const uint8_t vicRes : { static_cast<uint8_t>(0U), static_cast<uint8_t>(1U), static_cast<uint8_t>(2U) }) {
        QByteArray payload = makePayload(
            vicRes,
            static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR),
            10U,
            State::EXPORT_FEATURE_CHAR_COLORS);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.characterMode(), static_cast<State::CharacterMode>(vicRes));
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_CHAR_COLORS));
        QCOMPARE(state.colorMaps(), kExpectedColorMaps);
        QCOMPARE(
            res.value().bytesRead,
            static_cast<qint64>(sizeof(StateImport::VChar64Header))
                + static_cast<qint64>(sizeof(StateImport::VChar64V5ExtHeader))
                + 2048LL
                + 256LL
                + 72LL);
    }

    // 2. color_mode = 0 (GLOBAL) and 1 (PER_TILE) preserve non-default _colorMaps on load
    for (const uint8_t nonPerCharMode : {
             static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL),
             static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE) }) {
        QByteArray payload = makePayload(0U, nonPerCharMode, 6U, State::EXPORT_FEATURE_ALL);
        QBuffer buf(&payload);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(res.isOk());
        QCOMPARE(state.getForegroundColorMode(), static_cast<State::ForegroundColorMode>(nonPerCharMode));
        QCOMPARE(state.colorMaps(), kExpectedColorMaps);
    }
}

void StateImportTest::testVChar64V5ErrorHandlingOomBombAndTruncation()
{
    const auto seedState = [](State& state) {
        std::vector<State::MapBuffer> seedMaps = {
            State::MapBuffer(20U, 0x11U),
            State::MapBuffer(20U, 0x22U),
        };
        std::vector<State::ColorMapBuffer> seedColorMaps = {
            State::ColorMapBuffer(20U, 0x05U),
            State::ColorMapBuffer(20U, 0x0AU),
        };
        QVERIFY(state.replaceMaps(QSize(5, 4), std::move(seedMaps), std::move(seedColorMaps)));
        state.setPenColorDirect(State::PEN_BACKGROUND3, 11U);
    };

    const auto verifySeededUntouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.mapSize(), QSize(5, 4));
        QCOMPARE(state.mapAt(0), State::MapBuffer(20U, 0x11U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(20U, 0x22U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(20U, 0x05U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(20U, 0x0AU));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 11);
    };

    const auto makeV5Header = [](uint8_t numMaps, uint16_t width, uint16_t height) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.map_width = qToLittleEndian<quint16>(width);
        hdr.map_height = qToLittleEndian<quint16>(height);
        hdr.num_maps = numMaps;
        return hdr;
    };

    // Check 1: num_maps == 0 in v5 -> HeaderOutOfBounds
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(0U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256 + 16, '\x00');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeededUntouched(state);
    }

    // Check 2: 4.08 GiB OOM bomb (255 x 4096 x 4096) rejected before reading payload
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(255U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        CountingBufferDevice dev(raw);

        const auto res = StateImport::loadVChar64(state, dev);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(raw.size()));
        verifySeededUntouched(state);
    }

    // Check 3: Moderate over-cap (5 x 4096 x 4096 = 80 MiB > 64 MiB) -> InvalidDimensions
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(5U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        verifySeededUntouched(state);
    }

    // Check 4: Pre-allocation EOF / truncated payload on random-access QBuffer -> FileReadFailed
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(4U, 100U, 100U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(25000, '\x11'); // 25,000 bytes instead of 80,000 bytes (4*100*100*2)
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeededUntouched(state);
    }

    // Check 5: Sequential QIODevice EOF mid-map 2 -> FileReadFailed, state untouched
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(3U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(24, '\x33'); // 24 bytes instead of 96 bytes (3*16*2)
        SequentialBufferDevice seq(raw);
        QVERIFY(seq.isSequential());

        const auto res = StateImport::loadVChar64(state, seq);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeededUntouched(state);
    }
}

void StateImportTest::testVChar64V5ColorTailOomAndTruncation()
{
    class FakeSizedDevice final : public QIODevice {
    public:
        FakeSizedDevice(QByteArray prefixData, qint64 declaredTotalSize)
            : _prefix(std::move(prefixData))
            , _declaredSize(declaredTotalSize)
        {
        }

        bool isSequential() const override { return false; }
        qint64 size() const override { return _declaredSize; }
        [[nodiscard]] qint64 bytesRead() const noexcept { return _bytesRead; }

    protected:
        qint64 readData(char* dst, qint64 max_len) override
        {
            const qint64 cur = pos();
            if (cur >= _prefix.size() || max_len <= 0) {
                return 0;
            }
            const qint64 avail = _prefix.size() - cur;
            const qint64 to_read = std::min(avail, max_len);
            std::memcpy(dst, _prefix.constData() + cur, static_cast<size_t>(to_read));
            _bytesRead += to_read;
            return to_read;
        }

        qint64 writeData(const char*, qint64) override { return -1; }

    private:
        QByteArray _prefix;
        qint64 _declaredSize = 0;
        qint64 _bytesRead = 0;
    };

    const auto seedState = [](State& state) {
        std::vector<State::MapBuffer> seedMaps = {
            State::MapBuffer(12U, 0x41U),
            State::MapBuffer(12U, 0x42U),
        };
        std::vector<State::ColorMapBuffer> seedColors = {
            State::ColorMapBuffer(12U, 0x03U),
            State::ColorMapBuffer(12U, 0x07U),
        };
        QVERIFY(state.replaceMaps(QSize(4, 3), std::move(seedMaps), std::move(seedColors)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto verifySeededUntouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.mapAt(0), State::MapBuffer(12U, 0x41U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(12U, 0x42U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(12U, 0x03U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(12U, 0x07U));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto makeV5Header = [](uint8_t numMaps, uint16_t width, uint16_t height) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        hdr.map_width = qToLittleEndian<quint16>(width);
        hdr.map_height = qToLittleEndian<quint16>(height);
        hdr.num_maps = numMaps;
        return hdr;
    };

    // 1. OOM guard for 2 * total_map_bytes: 5x4096x4096 -> InvalidDimensions;
    //    4x4096x4096 reporting only 1 * 64 MiB payload -> FileReadFailed pre-allocation in < 50 ms
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(5U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        verifySeededUntouched(state);
    }
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(4U, 4096U, 4096U);
        QByteArray prefix(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(prefix, 0U, 1U, 256U, 256U);
        prefix.append(2048, '\x00');
        prefix.append(256, '\x0B');
        const qint64 onlyOnePlaneSize = static_cast<qint64>(prefix.size()) + static_cast<qint64>(64ULL * 1024ULL * 1024ULL);
        FakeSizedDevice dev(prefix, onlyOnePlaneSize);

        const auto res = StateImport::loadVChar64(state, dev);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(prefix.size()));
        verifySeededUntouched(state);
    }

    // 2. Random-access color-tail truncation: full 40,000 tile bytes + 39,999 color bytes (1 short) -> FileReadFailed
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(4U, 100U, 100U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(40000, '\x11');
        raw.append(39999, '\x02');
        QBuffer buf(&raw);

        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeededUntouched(state);
    }

    // 3. Sequential color-tail truncation: full 48 tile bytes + 24 color bytes (1.5 color maps) -> FileReadFailed
    {
        State state;
        seedState(state);
        const auto hdr = makeV5Header(3U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(48, '\x33');
        raw.append(24, '\x04');
        SequentialBufferDevice seq(raw);
        QVERIFY(seq.isSequential());

        const auto res = StateImport::loadVChar64(state, seq);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeededUntouched(state);
    }
}

void StateImportTest::testLoadingSingleMapFormatResetsMultiMapState()
{
    const auto seedFourMaps = [](State& state) {
        state.reset();
        std::vector<State::MapBuffer> maps(4U, State::MapBuffer(1000U, 0x20U));
        std::vector<State::ColorMapBuffer> colorMaps(4U, State::ColorMapBuffer(1000U, 0x05U));
        QVERIFY(state.replaceMaps(QSize(40, 25), std::move(maps), std::move(colorMaps)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setMapIndex(3);
        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.getMapIndex(), 3);
    };

    const auto verifySingleDefaultColorMap = [](const State& state) {
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        QCOMPARE(
            state.colorMap().size(),
            static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
        for (const uint8_t c : state.colorMap()) {
            QCOMPARE(c, State::TILE_COLORS_DEFAULT);
        }
    };

    // (a) Legacy .vchar64proj v3
    {
        State state;
        seedFourMaps(state);

        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 3U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.map_width = qToLittleEndian<quint16>(3U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x00');
        raw.append(256, '\x01');
        raw.append(6, '\x42');
        QBuffer buf(&raw);

        QVERIFY(StateImport::loadVChar64(state, buf).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verifySingleDefaultColorMap(state);
    }

    // (b) Synthetic CTM v4
    {
        State state;
        seedFourMaps(state);

        QByteArray ctm4 = buildSyntheticCtm4(
            1U, 0U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, 0x05U);
        QBuffer buf(&ctm4);

        QVERIFY(StateImport::loadCTM(state, buf).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verifySingleDefaultColorMap(state);
    }

    // (c) Synthetic CTM v5
    {
        State state;
        seedFourMaps(state);

        QByteArray ctm5 = buildSyntheticCtm5(
            0x03U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, { 0U, 1U, 2U, 3U });
        QBuffer buf(&ctm5);

        QVERIFY(StateImport::loadCTM(state, buf).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verifySingleDefaultColorMap(state);
    }
}

void StateImportTest::testKoalaBoundaryLengthsRejection()
{
    for (const qsizetype tooShort : { static_cast<qsizetype>(0), static_cast<qsizetype>(2), static_cast<qsizetype>(10001) }) {
        QByteArray raw(tooShort, '\x00');
        QBuffer buf(&raw);
        const auto res = StateImport::loadKoala(buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
    }

    // Exact 10,002 bytes (valid without background byte -> bg == 0)
    {
        QByteArray raw(10002, '\x00');
        raw[0] = 0x00;
        raw[1] = 0x60;
        QBuffer buf(&raw);
        const auto res = StateImport::loadKoala(buf);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().loadAddress, static_cast<uint16_t>(0x6000U));
        QCOMPARE(res.value().backgroundColor, static_cast<uint8_t>(0U));
    }

    // Exact 10,003 bytes (valid with bg = 0xFB -> masked to 0x0B)
    {
        QByteArray raw(10003, '\x00');
        raw[10002] = static_cast<char>(0xFBU);
        QBuffer buf(&raw);
        const auto res = StateImport::loadKoala(buf);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().backgroundColor, static_cast<uint8_t>(0x0BU));
    }

    // Oversized 10,004 and 65,536 bytes -> rejected cleanly
    for (const qsizetype tooLong : { static_cast<qsizetype>(10004), static_cast<qsizetype>(65536) }) {
        QByteArray raw(tooLong, '\x00');
        QBuffer buf(&raw);
        const auto res = StateImport::loadKoala(buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
}

void StateImportTest::testViceSnapshotZeroModuleLengthInfiniteLoopRegression()
{
    auto buildSnapshotPrefix = []() {
        StateImport::VICESnapshotHeader hdr { };
        static constexpr char kMagic[19] = {
            'V', 'I', 'C', 'E', ' ', 'S', 'n', 'a', 'p', 's', 'h', 'o', 't', ' ', 'F', 'i', 'l', 'e', '\032'
        };
        std::memcpy(hdr.id, kMagic, sizeof(kMagic));
        hdr.major = 1U;
        hdr.minor = 1U;
        std::memcpy(hdr.machine, "C64", 4);

        StateImport::VICESnapshotVersion ver { };
        static constexpr char kVerMagic[13] = {
            'V', 'I', 'C', 'E', ' ', 'V', 'e', 'r', 's', 'i', 'o', 'n', '\032'
        };
        std::memcpy(ver.id, kVerMagic, sizeof(kVerMagic));

        QByteArray out;
        out.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        out.append(reinterpret_cast<const char*>(&ver), static_cast<qsizetype>(sizeof(ver)));
        return out;
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> colorRam { };
    std::array<uint8_t, 64> vicRegs { };
    uint16_t charsetAddr = 0;
    uint16_t screenAddr = 0;

    // 1. Module length = 0 (infinite-loop regression) and module length = 21 (< 22-byte header)
    for (const uint32_t badLen : { 0U, 21U }) {
        QByteArray snap = buildSnapshotPrefix();
        StateImport::VICESnapshotModule mod { };
        std::memcpy(mod.moduleName, "UNKNOWN", 8);
        mod.length = qToLittleEndian<quint32>(badLen);
        snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        snap.append(64, '\x00');

        CountingBufferDevice dev(snap);
        const auto res = StateImport::parseVICESnapshot(
            dev,
            ram64k->data(),
            &charsetAddr,
            &screenAddr,
            colorRam.data(),
            vicRegs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
        // Header + optional version peek + single corrupt module header (no loop).
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(snap.size()));
    }

    // 2. Truncated C64MEM module (declares 22 + 32 bytes instead of 65,540 bytes)
    {
        QByteArray snap = buildSnapshotPrefix();

        auto appendDummyModule = [&](const char* name, size_t payloadBytes) {
            StateImport::VICESnapshotModule mod { };
            std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1U);
            mod.length = qToLittleEndian<quint32>(
                static_cast<quint32>(sizeof(mod) + payloadBytes));
            snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
            snap.append(static_cast<qsizetype>(payloadBytes), '\x00');
        };

        appendDummyModule("C64MEM", 32U); // Too small for VICESnapshotC64Mem!
        appendDummyModule("CIA2", sizeof(StateImport::VICESnapshotCIA2));
        appendDummyModule("VIC-II", sizeof(StateImport::VICESnapshotVICII));

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf,
            ram64k->data(),
            &charsetAddr,
            &screenAddr,
            colorRam.data(),
            vicRegs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
}

void StateImportTest::testCtm5UnexpandedColorMode2AndClampWarnings()
{
    auto appendLe16 = [](QByteArray& out, uint16_t val) {
        uint8_t le[2] { };
        qToLittleEndian<quint16>(val, le);
        out.append(reinterpret_cast<const char*>(le), 2);
    };

    // 1. Unexpanded CTM v5 with color_mode == 2 (Per-Char): char_attribs read BEFORE tile_data.
    {
        StateImport::CTMHeader5 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 5U;
        hdr.colors[0] = 0U;
        hdr.colors[1] = 1U;
        hdr.colors[2] = 2U;
        hdr.colors[3] = 3U;
        hdr.color_mode = 2U;
        hdr.flags = 0x01U; // Tile System ON, Expanded OFF
        hdr.num_chars = qToLittleEndian<quint16>(15U); // 16 chars
        hdr.num_tiles = qToLittleEndian<quint16>(3U); // 4 tiles
        hdr.tile_width = 2U;
        hdr.tile_height = 2U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(16 * 8, '\xAA');
        for (uint8_t c = 0U; c < 16U; ++c) {
            raw.append(static_cast<char>(0xF0U | c));
        }
        // 4 tiles x 4 sub-cells with lead chars {3, 7, 11, 14}.
        const std::array<uint16_t, 16> tileData = {
            3U,
            1U,
            2U,
            0U,
            7U,
            4U,
            5U,
            6U,
            11U,
            8U,
            9U,
            10U,
            14U,
            12U,
            13U,
            15U,
        };
        for (const uint16_t w : tileData) {
            appendLe16(raw, w);
        }
        for (const uint16_t m : { uint16_t { 0U }, uint16_t { 1U }, uint16_t { 2U }, uint16_t { 3U } }) {
            appendLe16(raw, m);
        }

        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 4);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int c = 0; c < 16; ++c) {
            QCOMPARE(state.charColors()[static_cast<size_t>(c)], static_cast<uint8_t>(c));
        }
    }

    // 2. Unexpanded CTM v5 (flags == 0x05, color_mode == 1) with num_tiles = 1,030 (> 1,024),
    //    a char index > 255 in tile_data, and a map cell >= 1,024.
    {
        StateImport::CTMHeader5 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 5U;
        hdr.color_mode = 1U;
        hdr.flags = 0x05U;
        hdr.num_chars = qToLittleEndian<quint16>(15U); // 16 chars
        hdr.num_tiles = qToLittleEndian<quint16>(1029U); // 1,030 tiles
        hdr.tile_width = 2U;
        hdr.tile_height = 2U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(16 * 8, '\x33');
        raw.append(16, '\x00'); // char_attribs skipped
        for (int t = 0; t < 1030; ++t) {
            for (int c = 0; c < 4; ++c) {
                const uint16_t ch = (t == 5 && c == 2) ? uint16_t { 300U } : static_cast<uint16_t>((t + c) % 16);
                appendLe16(raw, ch);
            }
        }
        for (int t = 0; t < 1030; ++t) {
            raw.append(static_cast<char>(static_cast<uint8_t>(t % 16)));
        }
        appendLe16(raw, 0U);
        appendLe16(raw, 1023U);
        appendLe16(raw, 1029U); // >= 1,024 -> clamped to 1,023
        appendLe16(raw, 10U);

        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.size() >= 4);
        QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
        QCOMPARE(state.getTileCharIndex(5, 0, 1), 255);
        QCOMPARE(state.tileColors()[1023], static_cast<uint8_t>(1023U % 16U));
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1023);
    }
}

void StateImportTest::testVChar64V5ArbitraryRoundTripAndLegacyIsolation()
{
    // 1. 300-tile 2x2 Arbitrary round-trip with 16-bit maps, PER_CHAR colors, addresses[3], and k16Bit.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        for (int t = 0; t < 300; ++t) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    state.setTileCharIndex(t, x, y, (t + x + y * 2) % 16, false);
                }
            }
            state.setTileColorDirect(t, static_cast<uint8_t>((t * 3 + 1) & 0x0F));
        }

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (size_t i = 0; i < 16U * 8U; ++i) {
            charset[i] = static_cast<uint8_t>((i * 19U + 5U) & 0xFFU);
        }
        state.setCharsetBytes(charset.data(), charset.size());

        std::vector<State::MapBuffer> maps(2U, State::MapBuffer(80U, uint16_t { 0U }));
        std::vector<State::ColorMapBuffer> colorMaps(2U, State::ColorMapBuffer(80U, uint8_t { 0U }));
        for (size_t m = 0U; m < 2U; ++m) {
            for (size_t cell = 0U; cell < 80U; ++cell) {
                maps[m][cell] = static_cast<uint16_t>((m * 150U + cell * 3U) % 300U);
                colorMaps[m][cell] = static_cast<uint8_t>((m * 5U + cell) & 0x0FU);
            }
        }
        QVERIFY(state.replaceMaps(QSize(10, 8), maps, colorMaps));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

        State::ExportProperties exp { };
        exp.addresses[0] = 0x3800U;
        exp.addresses[1] = 0x4000U;
        exp.addresses[2] = 0xD800U;
        exp.addresses[3] = 0x4800U;
        exp.features = State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_MAP;
        exp.format = State::EXPORT_FORMAT_ASM;
        exp.mapWidth = State::MapExportWidth::k16Bit;
        state.setExportPropertiesDirect(exp);

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString path = tempDir.filePath(QStringLiteral("arb300.vchar64proj"));

        const auto saveRes = StateExport::saveVChar64(state, path);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));

        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray raw = file.readAll();
        QVERIFY(raw.size() >= 48);
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&ext, raw.constData() + sizeof(StateImport::VChar64Header), sizeof(ext));
        QCOMPARE(ext.tile_layout_mode, static_cast<uint8_t>(1U));
        QCOMPARE(ext.map_cell_width, static_cast<uint8_t>(2U));
        QCOMPARE(qFromLittleEndian<quint16>(ext.num_tiles), static_cast<quint16>(300U));
        QCOMPARE(qFromLittleEndian<quint16>(ext.colors_count), static_cast<quint16>(300U));
        QCOMPARE(qFromLittleEndian<quint16>(ext.address_tiles), static_cast<quint16>(0x4800U));
        QCOMPARE(ext.map_export_width, static_cast<uint8_t>(2U));

        State reloaded;
        const auto loadRes = StateImport::loadVChar64(reloaded, path);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(reloaded.tileProperties(), state.tileProperties());
        QCOMPARE(reloaded.tileTable(), state.tileTable());
        for (int t = 0; t < 300; ++t) {
            QCOMPARE(reloaded.tileColors()[static_cast<size_t>(t)], state.tileColors()[static_cast<size_t>(t)]);
        }
        QCOMPARE(reloaded.maps(), state.maps());
        QCOMPARE(reloaded.colorMaps(), state.colorMaps());
        QCOMPARE(reloaded.exportProperties(), state.exportProperties());
    }

    // 2. v1-after-Arbitrary stale-map isolation.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        QVERIFY(state.replaceMap(QSize(10, 10), State::MapBuffer(100U, uint16_t { 299U })));

        const QString v1Path = SourcePath(QStringLiteral("tests/caren_1x2_v1.vchar64proj"));
        QVERIFY(QFileInfo::exists(v1Path));
        const auto res = StateImport::loadVChar64(state, v1Path);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.mapSize(), QSize(40, 25));
        for (const uint16_t cell : state.map()) {
            QCOMPARE(cell, static_cast<uint16_t>(0x20U));
        }
    }

    // 3. v2-v4 256-byte color read compatibility resets slots 256..1,023 to TILE_COLORS_DEFAULT.
    {
        State state;
        for (int i = 0; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            state.setTileColorDirect(i, 7U);
        }

        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 3U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(2048, '\x11');
        raw.append(256, '\x05');
        raw.append(4, '\x2A');

        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(res.isOk());
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(sizeof(hdr) + 2048 + 256 + 4));
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x05U));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
    }
}

void StateImportTest::testVChar64V5ExtHeaderAdversarialRejection()
{
    const auto seedState = [](State& state) {
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 7U })));
    };
    const auto verifySeeded = [](const State& state) {
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 10);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), State::MapBuffer(12U, uint16_t { 7U }));
    };
    const auto buildV5Base = [](
                                 uint8_t tileW,
                                 uint8_t tileH,
                                 uint8_t interleaved,
                                 uint8_t layoutMode,
                                 uint8_t mapCellWidth,
                                 uint16_t numTiles,
                                 uint16_t colorsCount,
                                 uint8_t mapExportWidth = 0U,
                                 uint8_t numMaps = 1U,
                                 uint16_t mapW = 2U,
                                 uint16_t mapH = 2U) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = tileW;
        hdr.tile_height = tileH;
        hdr.char_interleaved = interleaved;
        hdr.map_width = qToLittleEndian<quint16>(mapW);
        hdr.map_height = qToLittleEndian<quint16>(mapH);
        hdr.num_maps = numMaps;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        appendV5ExtHeader(raw, layoutMode, mapCellWidth, numTiles, colorsCount, 0x4800U, mapExportWidth);
        raw.append(2048, '\x00');
        raw.append(static_cast<qsizetype>(colorsCount), '\x05');
        if (layoutMode == 1U) {
            raw.append(static_cast<qsizetype>(numTiles) * tileW * tileH, '\x01');
        }
        const qsizetype cells = static_cast<qsizetype>(numMaps) * mapW * mapH;
        raw.append(cells * mapCellWidth, '\x00');
        raw.append(cells, '\x03');
        return raw;
    };

    // 1. tile_layout_mode > 1
    {
        State state;
        seedState(state);
        QByteArray raw = buildV5Base(1U, 1U, 1U, 2U, 1U, 256U, 256U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 2. map_cell_width not in {1, 2}
    for (const uint8_t badWidth : { uint8_t { 0U }, uint8_t { 3U } }) {
        State state;
        seedState(state);
        QByteArray raw = buildV5Base(1U, 1U, 1U, 0U, badWidth, 256U, 256U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 3. num_tiles == 0 or > 1,024
    for (const uint16_t badTiles : { uint16_t { 0U }, uint16_t { 1025U }, uint16_t { 65535U } }) {
        State state;
        seedState(state);
        QByteArray raw = buildV5Base(1U, 1U, 1U, 1U, 2U, badTiles, 256U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 4. tile_layout_mode == 1 && num_tiles > 256 && map_cell_width == 1
    {
        State state;
        seedState(state);
        QByteArray raw = buildV5Base(2U, 2U, 1U, 1U, 1U, 300U, 300U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 5. Formulaic mismatched num_tiles or Arbitrary interleaved != 1
    {
        State state;
        seedState(state);
        QByteArray rawFormula = buildV5Base(2U, 2U, 1U, 0U, 1U, 256U, 256U); // expected 64
        QBuffer bufFormula(&rawFormula);
        const auto resFormula = StateImport::loadVChar64(state, bufFormula);
        QVERIFY(!resFormula.isOk());
        QCOMPARE(resFormula.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);

        QByteArray rawArb = buildV5Base(2U, 2U, 2U, 1U, 1U, 100U, 100U); // interleaved != 1
        QBuffer bufArb(&rawArb);
        const auto resArb = StateImport::loadVChar64(state, bufArb);
        QVERIFY(!resArb.isOk());
        QCOMPARE(resArb.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 6. colors_count == 0 or > 1,024
    for (const uint16_t badColors : { uint16_t { 0U }, uint16_t { 1025U } }) {
        State state;
        seedState(state);
        QByteArray raw = buildV5Base(1U, 1U, 1U, 1U, 1U, 10U, badColors);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 7. map_export_width > 2 clamps to kAuto with warning
    {
        State state;
        QByteArray raw = buildV5Base(1U, 1U, 1U, 0U, 1U, 256U, 256U, 99U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(!res.value().warnings.isEmpty());
        QCOMPARE(state.exportProperties().mapWidth, State::MapExportWidth::kAuto);
    }

    // 8. Truncated stream before VChar64V5ExtHeader & truncated _tileTable & OOM pre-check
    {
        State state;
        seedState(state);
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 5U;
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.num_maps = 1U;
        QByteArray truncExt(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        truncExt.append(8, '\x00'); // half of VChar64V5ExtHeader
        QBuffer bufExt(&truncExt);
        const auto resExt = StateImport::loadVChar64(state, bufExt);
        QVERIFY(!resExt.isOk());
        QCOMPARE(resExt.error().code, vchar64::ErrorCode::FileTooSmall);
        verifySeeded(state);

        QByteArray truncTable = buildV5Base(2U, 2U, 1U, 1U, 2U, 300U, 300U);
        truncTable.truncate(static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)) + 2048 + 300 + 50);
        QBuffer bufTable(&truncTable);
        const auto resTable = StateImport::loadVChar64(state, bufTable);
        QVERIFY(!resTable.isOk());
        QCOMPARE(resTable.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeeded(state);

        // 4 x 4096 x 4096 with map_cell_width == 2 (approaching kMaxTotalMapCells) truncated -> < 50 ms FileReadFailed
        QByteArray hugeTrunc = buildV5Base(2U, 2U, 1U, 1U, 2U, 300U, 300U, 0U, 1U, 2U, 2U);
        // Patch hdr for num_maps = 4, map_width = 4096, map_height = 4096
        StateImport::VChar64Header hugeHdr { };
        std::memcpy(hugeHdr.id, "VChar", 5);
        hugeHdr.version = 5U;
        hugeHdr.num_chars = qToLittleEndian<quint16>(256U);
        hugeHdr.tile_width = 2U;
        hugeHdr.tile_height = 2U;
        hugeHdr.char_interleaved = 1U;
        hugeHdr.map_width = qToLittleEndian<quint16>(4096U);
        hugeHdr.map_height = qToLittleEndian<quint16>(4096U);
        hugeHdr.num_maps = 4U;
        std::memcpy(hugeTrunc.data(), &hugeHdr, sizeof(hugeHdr));
        CountingBufferDevice devHuge(hugeTrunc);
        const auto resHuge = StateImport::loadVChar64(state, devHuge);
        QVERIFY(!resHuge.isOk());
        QCOMPARE(resHuge.error().code, vchar64::ErrorCode::FileReadFailed);
        QVERIFY(devHuge.bytesRead() <= static_cast<qint64>(hugeTrunc.size()));
        verifySeeded(state);
    }
}

void StateImportTest::testCtm9TextModesAndEcm()
{
    // 1. Text_HR + Per-project global color (color_method == 0) + 1x1 Formulaic (TILESYS == false)
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 0U;
        opts.color_method = 0U;
        opts.has_tile_system = false;
        opts.bg_colors = { 0xF6U, 0xF2U, 0xF5U, 0xF9U }; // high nibbles must be masked
        opts.proj_colors = { 0xFEU, 0x00U, 0x00U };
        opts.num_chars = 8U;
        opts.map_width = 3U;
        opts.map_height = 2U;
        opts.map_cells = { 0U, 1U, 2U, 3U, 4U, 5U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 5);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.mapSize(), QSize(3, 2));
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 5);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    }

    // 2. Text_MC + Per-tile color (color_method == 1) + 2x2 Arbitrary Tile System
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 1U;
        opts.color_method = 1U;
        opts.has_tile_system = true;
        opts.bg_colors = { 0U, 11U, 12U, 15U };
        opts.proj_colors = { 1U, 0U, 0U };
        opts.num_chars = 16U;
        opts.num_tiles = 3U;
        opts.tile_width = 2U;
        opts.tile_height = 2U;
        opts.tile_data = {
            0U,
            1U,
            2U,
            3U,
            4U,
            5U,
            6U,
            7U,
            8U,
            9U,
            10U,
            11U,
        };
        opts.tile_colors = { 0xFAU, 0xF3U, 0xFDU };
        opts.tile_names = { QByteArray("Ground"), QByteArray("Wall"), QByteArray("") };
        opts.map_width = 2U;
        opts.map_height = 2U;
        opts.map_cells = { 0U, 1U, 2U, 1U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 3);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 7);
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(0x0AU));
        QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(0x03U));
        QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(0x0DU));
        QCOMPARE(state.getTileName(0), QStringLiteral("Ground"));
        QCOMPARE(state.getTileName(1), QStringLiteral("Wall"));
        QVERIFY(state.getTileName(2).isEmpty());
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 2);
    }

    // 3. Text_EC + Per-char color (color_method == 2) + 1x1 lossless PER_CHAR_DEF
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 2U;
        opts.color_method = 2U;
        opts.has_tile_system = false;
        opts.bg_colors = { 0U, 6U, 2U, 5U };
        opts.proj_colors = { 1U, 0U, 0U };
        opts.num_chars = 4U;
        opts.char_colors = { 1U, 7U, 10U, 14U };
        opts.map_width = 2U;
        opts.map_height = 1U;
        opts.map_cells = { 0U, 3U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 5);
        QCOMPARE(state.charColors()[0], static_cast<uint8_t>(1U));
        QCOMPARE(state.charColors()[1], static_cast<uint8_t>(7U));
        QCOMPARE(state.charColors()[2], static_cast<uint8_t>(10U));
        QCOMPARE(state.charColors()[3], static_cast<uint8_t>(14U));
    }

    // 4. Text_EC + Per-char color (color_method == 2) + 2x2 Arbitrary -> lossless PER_CHAR_DEF (zero warnings)
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 2U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.bg_colors = { 0U, 4U, 8U, 12U };
        opts.num_chars = 256U;
        opts.charset_bytes.assign(256U * 8U, 0x00U);
        for (size_t row = 0U; row < 8U; ++row) {
            opts.charset_bytes[1U * 8U + row] = 0xFFU;
        }
        opts.char_colors.assign(256U, 1U);
        opts.char_colors[0x00U] = 3U;
        opts.char_colors[0x40U] = 7U;
        opts.char_colors[0x81U] = 10U;
        opts.char_colors[0x02U] = 5U;

        opts.num_tiles = 3U;
        opts.tile_width = 2U;
        opts.tile_height = 2U;
        opts.tile_data = {
            0x00U,
            0x00U,
            0x00U,
            0x81U,
            0x00U,
            0x40U,
            0x40U,
            0x40U,
            0x02U,
            0x02U,
            0x02U,
            0x02U,
        };
        opts.map_width = 3U;
        opts.map_height = 1U;
        opts.map_cells = { 0U, 1U, 2U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0x00U], static_cast<uint8_t>(3U));
        QCOMPARE(state.charColors()[0x40U], static_cast<uint8_t>(7U));
        QCOMPARE(state.charColors()[0x81U], static_cast<uint8_t>(10U));
        QCOMPARE(state.charColors()[0x02U], static_cast<uint8_t>(5U));
    }
}

void StateImportTest::testCtm9BitmapModesNative()
{
    // 1. Bitmap_HR (stride 2: VmxLo, VmxHi), TILESYS == false, 1,000 chars, COLR_METH == 2 (lossless).
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 3U; // Bitmap_HR
        opts.color_method = 2U; // Per-char
        opts.has_tile_system = false;
        opts.bg_colors = { 0U, 2U, 3U, 4U };
        opts.proj_colors = { 14U, 6U, 1U }; // CmxLo=14, VmxLo=6, VmxHi=1
        opts.num_chars = 1000U;
        opts.charset_bytes.assign(1000U * 8U, 0x00U);
        opts.charset_bytes[999U * 8U + 0U] = 0xC3U;
        opts.char_colors.resize(1000U * 2U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            opts.char_colors[i * 2U + 0U] = static_cast<uint8_t>((i + 1U) & 0x0FU); // VmxLo
            opts.char_colors[i * 2U + 1U] = static_cast<uint8_t>((i + 7U) & 0x0FU); // VmxHi
        }
        opts.map_width = 40U;
        opts.map_height = 25U;
        opts.map_cells.resize(1000U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            opts.map_cells[i] = static_cast<uint16_t>(i);
        }

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.maxTiles(), 1000);
        QCOMPARE(state.charset()[999U * 8U], uint8_t { 0xC3U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(39, 24)), 999);
        const uint8_t expectedScr999 = static_cast<uint8_t>((((999U + 7U) & 0x0FU) << 4U) | ((999U + 1U) & 0x0FU));
        QCOMPARE(state.getScreenColorForChar(999), expectedScr999);
        // Bitmap pens come from proj_colors[3]: VmxHi=proj[2], VmxLo=proj[1], CmxLo=proj[0].
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 1);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 4);
    }

    // 2. Bitmap_MC (stride 3: CmxLo, VmxLo, VmxHi), TILESYS == true, COLR_METH == 1 (per-tile).
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 4U; // Bitmap_MC
        opts.color_method = 1U; // Per-tile
        opts.has_tile_system = true;
        opts.bg_colors = { 6U, 0U, 0U, 9U };
        opts.proj_colors = { 13U, 5U, 10U };
        opts.num_chars = 320U;
        opts.charset_bytes.assign(320U * 8U, 0x55U);
        opts.num_tiles = 4U;
        opts.tile_width = 2U;
        opts.tile_height = 2U;
        opts.tile_data = {
            0U,
            1U,
            2U,
            3U,
            300U,
            301U,
            302U,
            319U,
            10U,
            11U,
            12U,
            13U,
            20U,
            21U,
            22U,
            23U,
        };
        opts.tile_colors = {
            14U,
            2U,
            7U, // tile 0: CmxLo=14, VmxLo=2, VmxHi=7 -> scr=0x72
            15U,
            3U,
            8U, // tile 1: CmxLo=15, VmxLo=3, VmxHi=8 -> scr=0x83
            1U,
            4U,
            9U,
            0U,
            5U,
            10U,
        };
        opts.map_width = 2U;
        opts.map_height = 2U;
        opts.map_cells = { 0U, 1U, 2U, 3U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.activeCharCount(), 320);
        QCOMPARE(state.maxTiles(), 4);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 319);
        QCOMPARE(state.tileColors()[0], uint8_t { 14U });
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0x72U });
        QCOMPARE(state.tileColors()[1], uint8_t { 15U });
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0x83U });
    }

    // 3. Bitmap_MC, TILESYS == true, COLR_METH == 2 -> lossless PER_CHAR_DEF (zero warnings).
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 4U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.num_chars = 4U;
        opts.charset_bytes.assign(4U * 8U, 0x00U);
        opts.charset_bytes[1U * 8U] = 0xFFU;
        opts.charset_bytes[2U * 8U] = 0xAAU;
        opts.charset_bytes[3U * 8U] = 0x55U;
        opts.char_colors = {
            1U,
            0U,
            0U, // char 0
            2U,
            3U,
            4U, // char 1
            12U,
            4U,
            9U, // char 2
            12U,
            4U,
            9U, // char 3
        };
        opts.num_tiles = 1U;
        opts.tile_width = 2U;
        opts.tile_height = 2U;
        opts.tile_data = { 0U, 1U, 2U, 3U };
        opts.map_width = 1U;
        opts.map_height = 1U;
        opts.map_cells = { 0U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 1U });
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.charColors()[1], uint8_t { 2U });
        QCOMPARE(state.getScreenColorForChar(1), uint8_t { 0x43U });
        QCOMPARE(state.charColors()[2], uint8_t { 12U });
        QCOMPARE(state.getScreenColorForChar(2), uint8_t { 0x94U });
        QCOMPARE(state.charColors()[3], uint8_t { 12U });
        QCOMPARE(state.getScreenColorForChar(3), uint8_t { 0x94U });
    }

    // 4. Bitmap_HR COLR_METH == 0 (GLOBAL) and >4096 chars clamping + stream alignment.
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 3U;
        opts.color_method = 0U;
        opts.has_tile_system = false;
        opts.proj_colors = { 5U, 2U, 11U };
        opts.num_chars = 4100U; // > kMaxBitmapChars (4096)
        opts.charset_bytes.assign(4100U * 8U, 0x33U);
        opts.map_width = 2U;
        opts.map_height = 1U;
        opts.map_cells = { 4095U, 4099U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.activeCharCount(), State::kMaxBitmapChars);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4095);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 4095);
        QVERIFY(res.value().warnings.size() >= 2);
    }

    // 5. Truncated Bitmap color block -> FileReadFailed with untouched state.
    {
        State state;
        QVERIFY(state.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 5U })));
        SyntheticCtm9Options opts;
        opts.display_mode = 4U;
        opts.color_method = 2U;
        opts.has_tile_system = false;
        opts.num_chars = 8U;
        QByteArray raw = buildSyntheticCtm9(opts);
        // Truncate inside the 8*3=24-byte charset color block.
        raw.truncate(19 + 2 + 2 + 64 + 2 + 8 + 2 + 10);
        QBuffer buf(&raw);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(state.mapSize(), QSize(3, 3));
        QCOMPARE(state.map(), State::MapBuffer(9U, uint16_t { 5U }));
    }
}

void StateImportTest::testCtm9ClampingAndTileNames()
{
    SyntheticCtm9Options opts;
    opts.display_mode = 1U; // Text_MC
    opts.color_method = 2U; // Per-char
    opts.has_tile_system = true;
    opts.num_chars = 300U; // > 256
    opts.charset_bytes.resize(300U * 8U, 0xEEU);
    std::fill_n(opts.charset_bytes.begin(), 256U * 8U, static_cast<uint8_t>(0xA5U));
    opts.char_colors.assign(300U, 0x09U);

    opts.num_tiles = 1030U; // > 1024
    opts.tile_width = 2U;
    opts.tile_height = 2U;
    opts.tile_data.resize(1030U * 4U, 0U);
    for (size_t t = 0U; t < 1030U; ++t) {
        for (size_t c = 0U; c < 4U; ++c) {
            opts.tile_data[t * 4U + c] = (t == 5U && c == 2U)
                ? uint16_t { 300U }
                : static_cast<uint16_t>((t + c) % 16U);
        }
    }

    // Populate variable-length, empty, and 32-char tile names exceeding 4,096 total bytes
    // so SkipCtm9TileNames exercises multi-chunk reads and exact overshoot rewind.
    opts.tile_names.reserve(1030U);
    for (size_t t = 0U; t < 1030U; ++t) {
        if ((t % 3U) == 0U) {
            opts.tile_names.emplace_back(); // empty NUL-only name
        } else if ((t % 3U) == 1U) {
            opts.tile_names.emplace_back("Tile_Name_0123456789_ABCDEFGHIJK"); // 32 chars
        } else {
            opts.tile_names.emplace_back("Short");
        }
    }

    opts.map_width = 2U;
    opts.map_height = 2U;
    opts.map_cells = { 0U, 1023U, 1029U, 10U };

    QByteArray raw = buildSyntheticCtm9(opts);
    QBuffer buf(&raw);
    State state;
    const auto res = StateImport::loadCTM(state, buf);
    QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
    QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
    QVERIFY(res.value().warnings.size() >= 5);
    for (const uint8_t b : state.charset()) {
        QCOMPARE(b, static_cast<uint8_t>(0xA5U));
    }
    QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.charColors()[0], uint8_t { 0x09U });
    QVERIFY(state.getTileName(0).isEmpty());
    QCOMPARE(state.getTileName(1), QStringLiteral("Tile_Name_0123456789_ABCDEFGHIJK"));
    QCOMPARE(state.getTileName(2), QStringLiteral("Short"));
    QCOMPARE(state.getTileName(1021), QStringLiteral("Tile_Name_0123456789_ABCDEFGHIJK"));
    QCOMPARE(state.getTileName(1022), QStringLiteral("Short"));
    QVERIFY(state.getTileName(1023).isEmpty());
    QCOMPARE(state.getTileCharIndex(5, 0, 1), 255);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1023);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 10);
}

void StateImportTest::testCtm9AdversarialAndMalformedStreams()
{
    const auto seedState = [](State& state) {
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 7U })));
    };
    const auto verifySeeded = [](const State& state) {
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 10);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), State::MapBuffer(12U, uint16_t { 7U }));
    };

    // 1. Truncated < 19-byte header -> FileTooSmall
    {
        State state;
        seedState(state);
        QByteArray raw("CTM\x09", 4);
        raw.append(14, '\x00'); // 18 bytes total
        QBuffer buf(&raw);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
        verifySeeded(state);
    }

    // 2. Bad block marker ($DA $B9 and $00 $B0) -> InvalidMagic
    {
        State state;
        seedState(state);
        SyntheticCtm9Options opts;
        QByteArray badTag = buildSyntheticCtm9(opts);
        badTag[19 + 1] = static_cast<char>(0xB9U);
        QBuffer bufTag(&badTag);
        const auto resTag = StateImport::loadCTM(state, bufTag);
        QVERIFY(!resTag.isOk());
        QCOMPARE(resTag.error().code, vchar64::ErrorCode::InvalidMagic);
        verifySeeded(state);

        QByteArray badMagic = buildSyntheticCtm9(opts);
        badMagic[19] = static_cast<char>(0x00U);
        QBuffer bufMagic(&badMagic);
        const auto resMagic = StateImport::loadCTM(state, bufMagic);
        QVERIFY(!resMagic.isOk());
        QCOMPARE(resMagic.error().code, vchar64::ErrorCode::InvalidMagic);
        verifySeeded(state);
    }

    // 3. Out-of-bounds display_mode == 5, color_method == 3, color_method == 1 without TILESYS
    {
        State state;
        seedState(state);

        SyntheticCtm9Options badMode;
        badMode.display_mode = 5U;
        QByteArray rawMode = buildSyntheticCtm9(badMode);
        QBuffer bufMode(&rawMode);
        const auto resMode = StateImport::loadCTM(state, bufMode);
        QVERIFY(!resMode.isOk());
        QCOMPARE(resMode.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);

        SyntheticCtm9Options badColor;
        badColor.color_method = 3U;
        QByteArray rawColor = buildSyntheticCtm9(badColor);
        QBuffer bufColor(&rawColor);
        const auto resColor = StateImport::loadCTM(state, bufColor);
        QVERIFY(!resColor.isOk());
        QCOMPARE(resColor.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);

        SyntheticCtm9Options perTileNoSys;
        perTileNoSys.color_method = 1U;
        perTileNoSys.has_tile_system = false;
        QByteArray rawNoSys = buildSyntheticCtm9(perTileNoSys);
        QBuffer bufNoSys(&rawNoSys);
        const auto resNoSys = StateImport::loadCTM(state, bufNoSys);
        QVERIFY(!resNoSys.isOk());
        QCOMPARE(resNoSys.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verifySeeded(state);
    }

    // 4. Invalid tile dimensions (0x2, 33x2, 2x33) -> InvalidDimensions
    for (const std::pair<uint8_t, uint8_t> badDims : {
             std::pair<uint8_t, uint8_t> { 0U, 2U },
             std::pair<uint8_t, uint8_t> { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 2U },
             std::pair<uint8_t, uint8_t> { 2U, static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1) },
         }) {
        State state;
        seedState(state);
        SyntheticCtm9Options opts;
        opts.has_tile_system = true;
        opts.num_tiles = 1U;
        opts.tile_width = badDims.first;
        opts.tile_height = badDims.second;
        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        verifySeeded(state);
    }

    // 5. Crafted OOM map (4096x4096) on a tiny stream -> FileReadFailed pre-allocation
    {
        State state;
        seedState(state);
        SyntheticCtm9Options opts;
        opts.num_chars = 1U;
        opts.map_width = 1U;
        opts.map_height = 1U;
        QByteArray raw = buildSyntheticCtm9(opts);
        // Patch map_width and map_height at the map block header (6 bytes before end: 4B dims + 2B cell).
        const qsizetype mapDimsOffset = raw.size() - 6;
        qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + mapDimsOffset));
        qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + mapDimsOffset + 2));
        CountingBufferDevice dev(raw);
        const auto res = StateImport::loadCTM(state, dev);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        // loadCTM() peeks the 4-byte magic/version header and rewinds before dispatching to loadCTM9().
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(raw.size()) * 2);
        verifySeeded(state);
    }

    // 6. Missing NUL terminator in TILENAMES -> FileReadFailed without infinite loop
    {
        State state;
        seedState(state);
        SyntheticCtm9Options opts;
        opts.has_tile_system = true;
        opts.num_chars = 4U;
        opts.num_tiles = 2U;
        opts.tile_width = 1U;
        opts.tile_height = 1U;
        opts.tile_names = { QByteArray("Alpha"), QByteArray("Beta") };
        QByteArray raw = buildSyntheticCtm9(opts);
        // Replace all bytes after the tile-names block marker with non-NUL ASCII and truncate.
        const qsizetype alphaPos = raw.indexOf("Alpha");
        QVERIFY(alphaPos > 0);
        raw.truncate(alphaPos);
        raw.append(64, 'X');
        QBuffer buf(&raw);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        verifySeeded(state);
    }
}

void StateImportTest::testCtm9LocalCorpusIfConfigured()
{
    const QString corpusDir = qEnvironmentVariable("VCHAR64_CTM9_CORPUS_DIR");
    if (corpusDir.isEmpty()) {
        QSKIP("VCHAR64_CTM9_CORPUS_DIR is not set; skipping local CharPad Pro CTM9 corpus check.");
    }

    const std::array<QString, 2> kSubdirs = {
        QStringLiteral("Examples (CTM9)"),
        QStringLiteral("Examples (key maps)"),
    };

    int textCount = 0;
    int bitmapCount = 0;
    bool checkedCactus = false;
    bool checkedExcursion = false;
    bool checkedFloorKit = false;
    bool checkedEcmInvaders = false;

    for (const QString& subdir : kSubdirs) {
        const QString rootPath = QDir(corpusDir).filePath(subdir);
        QVERIFY2(QDir(rootPath).exists(), qPrintable(rootPath));

        QDirIterator it(rootPath, { QStringLiteral("*.ctm") }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString filePath = it.next();
            QFile probe(filePath);
            QVERIFY2(probe.open(QIODevice::ReadOnly), qPrintable(filePath));
            const QByteArray prefix = probe.read(5);
            QCOMPARE(prefix.size(), static_cast<qsizetype>(5));
            const uint8_t displayMode = static_cast<uint8_t>(prefix[4]);
            probe.close();

            State state;
            const auto res = StateImport::loadCTM(state, filePath);
            QVERIFY2(
                res.isOk(),
                qPrintable(QStringLiteral("%1: %2").arg(filePath, res.isOk() ? QString() : res.error().detail)));
            QCOMPARE(res.value().bytesRead, QFileInfo(filePath).size());
            for (const QString& warning : res.value().warnings) {
                QVERIFY2(
                    !warning.contains(QStringLiteral("Collapsed mixed per-character colors")),
                    qPrintable(QStringLiteral("%1 emitted mixed-color warning: %2").arg(filePath, warning)));
            }
            QCOMPARE(state.getUndoStack()->count(), 0);
            QCOMPARE(
                state.map().size(),
                static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
            for (const uint8_t color : state.tileColors()) {
                QVERIFY(color <= 0x0FU);
            }
            for (const uint8_t color : state.charColors()) {
                QVERIFY(color <= 0x0FU);
            }
            for (const uint8_t material : state.charMaterials()) {
                QVERIFY(material <= State::kMaxCharMaterial);
            }

            const QString baseName = QFileInfo(filePath).fileName();
            if (baseName == QStringLiteral("Cactus (4x4).ctm")) {
                QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
                QVERIFY(state.hasNonDefaultTileNames());
                checkedCactus = true;
            } else if (baseName == QStringLiteral("Excursion (4x4).ctm")) {
                QVERIFY(state.hasNonDefaultCharMaterials());
                checkedExcursion = true;
            } else if (baseName == QStringLiteral("Floor Kit S1 (4x4).ctm")) {
                QVERIFY(state.hasNonDefaultTileNames());
                checkedFloorKit = true;
            } else if (baseName == QStringLiteral("ECM Invaders (2x2).ctm")) {
                QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
                QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
                QVERIFY(state.hasNonDefaultCharColors());
                checkedEcmInvaders = true;
            }

            if (displayMode == 3U || displayMode == 4U) {
                QVERIFY(state.isBitmapMode());
                QCOMPARE(
                    state.characterMode(),
                    displayMode == 3U
                        ? State::CHARACTER_MODE_BITMAP_HIRES
                        : State::CHARACTER_MODE_BITMAP_MULTICOLOR);
                QCOMPARE(state.screenColorMaps().size(), state.maps().size());
                ++bitmapCount;
            } else {
                QVERIFY(!state.isBitmapMode());
                QVERIFY(state.screenColorMaps().empty());
                ++textCount;
            }
        }
    }

    QCOMPARE(textCount, 363);
    QCOMPARE(bitmapCount, 170);
    QCOMPARE(textCount + bitmapCount, 533);
    QVERIFY(checkedCactus);
    QVERIFY(checkedExcursion);
    QVERIFY(checkedFloorKit);
    QVERIFY(checkedEcmInvaders);
}

void StateImportTest::testVChar64V6BitmapImportValidationAndAdversarialRejection()
{
    const auto buildV6Payload = [](uint8_t version,
                                    uint8_t vicRes,
                                    uint16_t numChars,
                                    uint8_t layoutMode,
                                    uint8_t mapCellWidth,
                                    uint16_t numTiles,
                                    uint16_t colorsCount,
                                    uint8_t tileTableWidth,
                                    uint8_t hasScreenColors,
                                    uint8_t exportFeatures,
                                    uint16_t mapW,
                                    uint16_t mapH) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = version;
        hdr.vic_res = vicRes;
        hdr.num_chars = qToLittleEndian<quint16>(numChars);
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = 2U;
        hdr.map_width = qToLittleEndian<quint16>(mapW);
        hdr.map_height = qToLittleEndian<quint16>(mapH);
        hdr.export_features = exportFeatures;
        hdr.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext = makeV5ExtHeader(layoutMode, mapCellWidth, numTiles, colorsCount);
        if (version >= 6U) {
            ext.reserved[0] = tileTableWidth;
            ext.reserved[1] = hasScreenColors;
            qToLittleEndian<quint16>(0x4E00U, &ext.reserved[2]);
        }

        QByteArray out;
        out.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        out.append(reinterpret_cast<const char*>(&ext), static_cast<qsizetype>(sizeof(ext)));
        out.append(static_cast<qsizetype>(numChars) * 8, static_cast<char>(0x22U));
        out.append(static_cast<qsizetype>(colorsCount), static_cast<char>(0x0AU));
        if (layoutMode == 1U) {
            for (uint16_t t = 0U; t < numTiles; ++t) {
                if (tileTableWidth == 2U) {
                    appendCtm9Le16(out, static_cast<uint16_t>(t % std::max<uint16_t>(1U, numChars)));
                } else {
                    out.append(static_cast<char>(t & 0xFFU));
                }
            }
        }
        const size_t cells = static_cast<size_t>(mapW) * static_cast<size_t>(mapH);
        for (size_t i = 0U; i < cells; ++i) {
            if (mapCellWidth == 2U) {
                appendCtm9Le16(out, static_cast<uint16_t>(i % std::max<uint16_t>(1U, numTiles)));
            } else {
                out.append(static_cast<char>(i & 0xFFU));
            }
        }
        out.append(static_cast<qsizetype>(cells), static_cast<char>(0x0CU)); // color map
        if (version >= 6U && hasScreenColors == 1U) {
            out.append(static_cast<qsizetype>(colorsCount), static_cast<char>(0x74U)); // tile screen colors
            out.append(static_cast<qsizetype>(cells), static_cast<char>(0x93U)); // screen color map
        }
        return out;
    };

    // 1. v5 rejects vic_res == 3 and masks EXPORT_FEATURE_SCREEN_COLORS (0x80).
    {
        State state;
        QByteArray badV5 = buildV6Payload(5U, 3U, 256U, 0U, 1U, 256U, 256U, 0U, 0U, 0xFFU, 2U, 2U);
        QBuffer buf(&badV5);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

        QByteArray okV5 = buildV6Payload(5U, 0U, 256U, 0U, 1U, 256U, 256U, 0U, 0U, 0xFFU, 2U, 2U);
        QBuffer okBuf(&okV5);
        const auto okRes = StateImport::loadVChar64(state, okBuf);
        QVERIFY(okRes.isOk());
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
    }

    // 2. v6 Formulaic Bitmap_HR with 1,000 chars, 16-bit map cells, has_screen_colors=1, feature 0xFF.
    {
        State state;
        QByteArray raw = buildV6Payload(6U, 3U, 1000U, 0U, 2U, 1000U, 1000U, 2U, 1U, 0xFFU, 2U, 2U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.maxTiles(), 1000);
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V6_VALID_MASK));
        QCOMPARE(state.exportProperties().addresses[4], uint16_t { 0x4E00U });
        QCOMPARE(state.getScreenColorForTile(999), uint8_t { 0x74U });
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x93);
    }

    // 3. v6 Arbitrary Bitmap_MC with 4,096 tiles & chars, 16-bit tile table, has_screen_colors=0.
    {
        State state;
        QByteArray raw = buildV6Payload(6U, 4U, 4096U, 1U, 2U, 4096U, 4096U, 2U, 0U, 0x87U, 1U, 1U);
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.activeCharCount(), 4096);
        QCOMPARE(state.maxTiles(), 4096);
        QCOMPARE(state.getTileCharIndex(4095, 0, 0), 4095);
    }

    // 4. Adversarial rejections: bad tile_table_cell_width, bad has_screen_colors, Formulaic >256 with 8-bit map,
    //    num_chars == 0, truncated screen colors.
    const auto assertRejected = [](QByteArray raw, vchar64::ErrorCode expectedCode) {
        State state;
        QVERIFY(state.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 2U })));
        QBuffer buf(&raw);
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, expectedCode);
        QCOMPARE(state.mapSize(), QSize(3, 3));
    };

    assertRejected(buildV6Payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 3U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assertRejected(buildV6Payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 2U, 2U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assertRejected(buildV6Payload(6U, 3U, 300U, 0U, 1U, 300U, 300U, 2U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assertRejected(buildV6Payload(6U, 3U, 0U, 0U, 1U, 1U, 1U, 1U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);

    QByteArray truncatedScr = buildV6Payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 2U, 1U, 0x80U, 2U, 2U);
    truncatedScr.chop(2);
    assertRejected(truncatedScr, vchar64::ErrorCode::FileReadFailed);
}

void StateImportTest::testCtm4AndCtm5IntoReusedBitmapStateClearsScreenColorMapsAndSavesV5()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const auto initBitmapState = [](State& state) {
        const State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(512);
        const State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(512);
        const State::TileScreenColorsBuffer screenColors = State::makeDefaultTileScreenColorsBuffer(512);
        const State::MapBuffer map(16U, uint16_t { 0U });
        const State::ScreenColorMapBuffer screenMap(16U, uint8_t { 0x95U });
        QVERIFY(state.assignImportedBuffers(
            charset,
            tileColors,
            QSize(4, 4),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            screenColors,
            { screenMap }));
    };

    // 1. Load CTM v5 into a reused Bitmap State -> clears _screenColorMaps and saves as v5.
    {
        State state;
        initBitmapState(state);
        QVERIFY(state.isBitmapMode());
        QVERIFY(!state.screenColorMaps().empty());

        QByteArray ctm5 = buildSyntheticCtm5(
            /*flags=*/0x04U,
            /*colorMode=*/1U,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/255U,
            /*numTilesMinusOne=*/255U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/4U,
            /*mapHeight=*/4U,
            /*first256CharFill=*/0xAAU,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x07U,
            std::vector<uint16_t>(16U, uint16_t { 1U }));

        QBuffer buf(&ctm5);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QVERIFY(!state.isBitmapMode());
        QVERIFY(state.screenColorMaps().empty());
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::TILE_COLORS_BUFFER_SIZE));

        const QString savedPath = tempDir.filePath(QStringLiteral("ctm5_reused_bitmap.vchar64proj"));
        const vchar64::Result<void> saveRes = state.saveProject(savedPath);
        QVERIFY2(saveRes.isOk(), saveRes.isOk() ? "" : qPrintable(saveRes.error().detail));

        QFile savedFile(savedPath);
        QVERIFY(savedFile.open(QIODevice::ReadOnly));
        StateImport::VChar64Header hdr { };
        QCOMPARE(savedFile.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)), static_cast<qint64>(sizeof(hdr)));
        QCOMPARE(hdr.version, uint8_t { 5U });
    }

    // 2. Load CTM v4 into a reused Bitmap State -> clears _screenColorMaps and saves as v5.
    {
        State state;
        initBitmapState(state);
        QVERIFY(state.isBitmapMode());
        QVERIFY(!state.screenColorMaps().empty());

        QByteArray ctm4 = buildSyntheticCtm4(
            /*expanded=*/1U,
            /*colorMode=*/1U,
            /*vicRes=*/0U,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/255U,
            /*numTilesMinusOne=*/255U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/4U,
            /*mapHeight=*/4U,
            /*first256CharFill=*/0x55U,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x05U,
            /*mapFill=*/0x02U);

        QBuffer buf(&ctm4);
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QVERIFY(!state.isBitmapMode());
        QVERIFY(state.screenColorMaps().empty());
        QCOMPARE(state.activeCharCount(), 256);

        const QString savedPath = tempDir.filePath(QStringLiteral("ctm4_reused_bitmap.vchar64proj"));
        const vchar64::Result<void> saveRes = state.saveProject(savedPath);
        QVERIFY2(saveRes.isOk(), saveRes.isOk() ? "" : qPrintable(saveRes.error().detail));

        QFile savedFile(savedPath);
        QVERIFY(savedFile.open(QIODevice::ReadOnly));
        StateImport::VChar64Header hdr { };
        QCOMPARE(savedFile.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)), static_cast<qint64>(sizeof(hdr)));
        QCOMPARE(hdr.version, uint8_t { 5U });
    }
}

void StateImportTest::testCtm9DominantColorOver64DistinctColorsIn16x16BitmapTile()
{
    // (A) Bitmap Multicolor (display_mode = 4, color_method = 2, 3-byte stride {cmx_lo, vmx_lo, vmx_hi}):
    //     Assign 70 distinct (cmx, scr) pairs to cells 0..69 (exceeding the legacy 64-entry array cap),
    //     and assign a 71st unique pair (cmx = 0x0D, scr = 0x9E) to all 186 remaining cells 70..255.
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 4U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.tile_width = 16U;
        opts.tile_height = 16U;
        opts.num_chars = 256U;
        opts.num_tiles = 1U;
        opts.map_width = 1U;
        opts.map_height = 1U;
        opts.charset_bytes.assign(256U * 8U, uint8_t { 0xAAU });
        opts.tile_data.resize(256U);
        opts.char_colors.resize(256U * 3U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            opts.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t cmx = 0U;
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                // 70 unique pairs using cmx in [0..4], scr in [0..69], disjoint from (0x0D, 0x9E).
                cmx = static_cast<uint8_t>(i / 16U);
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i / 16U) & 0x0FU);
            } else {
                cmx = 0x0DU;
                vmx_lo = 0x0EU;
                vmx_hi = 0x09U; // packed screen color = (0x09 << 4) | 0x0E = 0x9E
            }
            opts.char_colors[i * 3U + 0U] = cmx;
            opts.char_colors[i * 3U + 1U] = vmx_lo;
            opts.char_colors[i * 3U + 2U] = vmx_hi;
        }

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(16, 16));
        QCOMPARE(state.charColors()[0U], uint8_t { 0x00U });
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.charColors()[69U], uint8_t { 4U });
        QCOMPARE(state.getScreenColorForChar(69), uint8_t { 0x45U });
        QCOMPARE(state.charColors()[70U], uint8_t { 0x0DU });
        QCOMPARE(state.getScreenColorForChar(70), uint8_t { 0x9EU });
        QCOMPARE(state.charColors()[255U], uint8_t { 0x0DU });
        QCOMPARE(state.getScreenColorForChar(255), uint8_t { 0x9EU });
    }

    // (B) Per-character preservation across all 256 sub-characters in a 16x16 Bitmap_MC tile.
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 4U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.tile_width = 16U;
        opts.tile_height = 16U;
        opts.num_chars = 256U;
        opts.num_tiles = 1U;
        opts.map_width = 1U;
        opts.map_height = 1U;
        opts.charset_bytes.assign(256U * 8U, uint8_t { 0x55U });
        opts.tile_data.resize(256U);
        opts.char_colors.resize(256U * 3U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            opts.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t cmx = 0U;
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                cmx = static_cast<uint8_t>(i / 16U);
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i / 16U) & 0x0FU);
            } else if (i < 110U) {
                cmx = 0x0CU;
                vmx_lo = 0x07U;
                vmx_hi = 0x07U;
            } else if (i < 150U) {
                cmx = 0x0BU;
                vmx_lo = 0x04U;
                vmx_hi = 0x05U;
            } else {
                const size_t unique_id = i;
                cmx = static_cast<uint8_t>(5U + (unique_id / 64U));
                vmx_lo = static_cast<uint8_t>(unique_id & 0x0FU);
                vmx_hi = static_cast<uint8_t>((unique_id >> 4U) & 0x0FU);
            }
            opts.char_colors[i * 3U + 0U] = cmx;
            opts.char_colors[i * 3U + 1U] = vmx_lo;
            opts.char_colors[i * 3U + 2U] = vmx_hi;
        }

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[80U], uint8_t { 0x0CU });
        QCOMPARE(state.getScreenColorForChar(80), uint8_t { 0x77U });
        QCOMPARE(state.charColors()[120U], uint8_t { 0x0BU });
        QCOMPARE(state.getScreenColorForChar(120), uint8_t { 0x54U });
    }

    // (C) Bitmap Hi-Res (display_mode = 3, color_method = 2, 2-byte stride {vmx_lo, vmx_hi}):
    //     all 256 sub-characters preserve their exact Screen RAM colors losslessly.
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 3U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.tile_width = 16U;
        opts.tile_height = 16U;
        opts.num_chars = 256U;
        opts.num_tiles = 1U;
        opts.map_width = 1U;
        opts.map_height = 1U;
        opts.charset_bytes.assign(256U * 8U, uint8_t { 0xFFU });
        opts.tile_data.resize(256U);
        opts.char_colors.resize(256U * 2U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            opts.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i >> 4U) & 0x0FU);
            } else {
                vmx_lo = 0x06U;
                vmx_hi = 0x0EU; // packed 0xE6
            }
            opts.char_colors[i * 2U + 0U] = vmx_lo;
            opts.char_colors[i * 2U + 1U] = vmx_hi;
        }

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(16, 16));
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.getScreenColorForChar(35), uint8_t { 0x23U });
        QCOMPARE(state.getScreenColorForChar(70), uint8_t { 0xE6U });
        QCOMPARE(state.getScreenColorForChar(255), uint8_t { 0xE6U });
    }
}

void StateImportTest::testVChar64V6RoundTrip16x25And32x32Tiles()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    auto verifyRoundTrip = [&](
                               const QString& filename,
                               State::CharacterMode mode,
                               int tile_width,
                               int tile_height,
                               int tile_count,
                               int char_count,
                               const QSize& map_size) {
        State src;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(char_count);
        for (size_t i = 0U; i < charset.size(); ++i) {
            charset[i] = static_cast<uint8_t>((i * 41U + 13U) & 0xFFU);
        }
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(tile_count);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(tile_count);
        for (int t = 0; t < tile_count; ++t) {
            tile_colors[static_cast<size_t>(t)] = static_cast<uint8_t>((t + 3) & 0x0F);
            tile_screen_colors[static_cast<size_t>(t)] = static_cast<uint8_t>(
                (((t * 3 + 1) & 0x0F) << 4) | ((t * 5 + 2) & 0x0F));
        }

        const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
        std::vector<uint16_t> tile_table(static_cast<size_t>(tile_count) * tile_area, uint16_t { 0U });
        for (size_t i = 0U; i < tile_table.size(); ++i) {
            tile_table[i] = static_cast<uint16_t>((i * 7U + 1U) % static_cast<size_t>(char_count));
        }

        const size_t map_cells = static_cast<size_t>(map_size.width()) * static_cast<size_t>(map_size.height());
        State::MapBuffer map(map_cells, uint16_t { 0U });
        State::ScreenColorMapBuffer screen_map(map_cells, State::kDefaultScreenColor);
        for (size_t i = 0U; i < map_cells; ++i) {
            map[i] = static_cast<uint16_t>(i % static_cast<size_t>(tile_count));
            screen_map[i] = static_cast<uint8_t>((i * 19U + 0x12U) & 0xFFU);
        }

        QVERIFY(src.assignImportedBuffers(
            charset,
            tile_colors,
            map_size,
            { map },
            { },
            State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, tile_count },
            tile_table,
            mode,
            tile_screen_colors,
            { screen_map }));

        const QString filePath = tempDir.filePath(filename);
        const auto saveRes = StateExport::saveVChar64(src, filePath);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));

        QFile savedFile(filePath);
        QVERIFY(savedFile.open(QIODevice::ReadOnly));
        StateImport::VChar64Header hdr { };
        QCOMPARE(savedFile.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)), static_cast<qint64>(sizeof(hdr)));
        QCOMPARE(hdr.version, uint8_t { 6U });
        QCOMPARE(hdr.tile_width, static_cast<uint8_t>(tile_width));
        QCOMPARE(hdr.tile_height, static_cast<uint8_t>(tile_height));

        State dst;
        const auto loadRes = StateImport::loadVChar64(dst, filePath);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(dst.characterMode(), mode);
        QCOMPARE(dst.tileProperties(), src.tileProperties());
        QCOMPARE(dst.charset(), src.charset());
        QCOMPARE(dst.tileTable(), src.tileTable());
        QCOMPARE(dst.tileColors(), src.tileColors());
        QCOMPARE(dst.tileScreenColors(), src.tileScreenColors());
        QCOMPARE(dst.mapSize(), src.mapSize());
        QCOMPARE(dst.map(), src.map());
        QCOMPARE(dst.screenColorMaps(), src.screenColorMaps());
    };

    // (A) 16x25 Arbitrary Bitmap Hi-Res (64 tiles, 1,200 chars, 4x16 map).
    verifyRoundTrip(
        QStringLiteral("font_16x25.vchar64proj"),
        State::CHARACTER_MODE_BITMAP_HIRES,
        16,
        25,
        64,
        1200,
        QSize(4, 16));

    // (B) 32x32 Arbitrary Bitmap Multicolor (8 tiles, 2,048 chars, 4x2 map).
    verifyRoundTrip(
        QStringLiteral("font_32x32.vchar64proj"),
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        32,
        32,
        8,
        2048,
        QSize(4, 2));

    // (C) Crafted 33x1 and 1x33 v6 headers must return InvalidDimensions leaving seeded State untouched.
    for (const std::pair<uint8_t, uint8_t> badDims : {
             std::pair<uint8_t, uint8_t> { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 1U },
             std::pair<uint8_t, uint8_t> { 1U, static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1) },
         }) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = 6U;
        hdr.vic_res = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = badDims.first;
        hdr.tile_height = badDims.second;
        hdr.char_interleaved = 1U;
        hdr.map_width = qToLittleEndian<quint16>(4U);
        hdr.map_height = qToLittleEndian<quint16>(4U);
        hdr.num_maps = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        QBuffer buf(&raw);

        State seeded;
        const State::CharsetBuffer expectedCharset = seeded.charset();
        const State::TileProperties expectedProps = seeded.tileProperties();
        const auto res = StateImport::loadVChar64(seeded, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(seeded.charset(), expectedCharset);
        QCOMPARE(seeded.tileProperties(), expectedProps);
    }
}

void StateImportTest::testCtm9MetadataImportAndCtm4Ctm5MaterialExtraction()
{
    // 1. CTM9 CHARMATRS (masked & 0x0F, clamped), TILETAGS (clamped), TILENAMES (sanitized <= 32 ASCII).
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 1U;
        opts.color_method = 2U;
        opts.has_tile_system = true;
        opts.num_chars = 16U;
        opts.char_materials.assign(16U, 0U);
        opts.char_materials[0] = 0xF3U; // high nibble masked -> 3
        opts.char_materials[5] = 0x0FU; // max 4-bit material -> 15
        opts.char_colors.assign(16U, 0x0AU);
        opts.num_tiles = 4U;
        opts.tile_width = 2U;
        opts.tile_height = 2U;
        opts.tile_tags = { 0U, 42U, 255U, 7U };
        opts.tile_names = {
            QByteArray("  Cactus\x01\x7F  "),
            QByteArray("1234567890123456789012345678901234567890"), // >32 chars -> truncated
            QByteArray(""),
            QByteArray("Wall/Floor"),
        };
        opts.map_width = 2U;
        opts.map_height = 2U;
        opts.map_cells = { 0U, 1U, 2U, 3U };

        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 3U });
        QCOMPARE(state.getCharMaterial(5), uint8_t { 15U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 0U });
        QVERIFY(state.hasNonDefaultTileTags());
        QCOMPARE(state.getTileTag(0), uint8_t { 0U });
        QCOMPARE(state.getTileTag(1), uint8_t { 42U });
        QCOMPARE(state.getTileTag(2), uint8_t { 255U });
        QCOMPARE(state.getTileTag(3), uint8_t { 7U });
        QVERIFY(state.hasNonDefaultTileNames());
        QCOMPARE(state.getTileName(0), QStringLiteral("Cactus"));
        QCOMPARE(state.getTileName(1), QStringLiteral("12345678901234567890123456789012"));
        QVERIFY(state.getTileName(2).isEmpty());
        QCOMPARE(state.getTileName(3), QStringLiteral("Wall/Floor"));
    }

    // 2. CTM9 all-zero materials / tags / empty names stay lazy-empty.
    {
        SyntheticCtm9Options opts;
        opts.display_mode = 0U;
        opts.color_method = 0U;
        opts.has_tile_system = true;
        opts.num_chars = 8U;
        opts.num_tiles = 2U;
        QByteArray raw = buildSyntheticCtm9(opts);
        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(state.charMaterials().empty());
        QVERIFY(state.tileTags().empty());
        QVERIFY(state.tileNames().empty());
    }

    // 3. CTM4 high-nybble material extraction across color_mode 0, 1, 2 (Addendum #1).
    for (const uint8_t colorMode : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 2U } }) {
        QByteArray ctm4 = buildSyntheticCtm4(
            /*expanded=*/1U,
            colorMode,
            /*vicRes=*/0U,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/15U,
            /*numTilesMinusOne=*/3U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/2U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0xAAU,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0xA5U, // material=0x0A, color=0x05
            /*mapFill=*/0x00U);
        QBuffer buf(&ctm4);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 0x0AU });
        QCOMPARE(state.getCharMaterial(15), uint8_t { 0x0AU });
        QCOMPARE(state.getCharMaterial(16), uint8_t { 0U });
    }

    // 4. CTM5 high-nybble material extraction across color_mode 0, 1, 2 (Addendum #1) + lazy-empty when 0.
    for (const uint8_t colorMode : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 2U } }) {
        QByteArray ctm5 = buildSyntheticCtm5(
            /*flags=*/0x00U,
            colorMode,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/15U,
            /*numTilesMinusOne=*/3U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/2U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0x55U,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x73U, // material=7, color=3
            std::vector<uint16_t>(4U, uint16_t { 0U }));
        QBuffer buf(&ctm5);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 7U });
        QCOMPARE(state.getCharMaterial(15), uint8_t { 7U });
    }
    {
        QByteArray ctm5ZeroMat = buildSyntheticCtm5(
            /*flags=*/0x00U,
            /*colorMode=*/2U,
            { 0U, 1U, 2U, 3U },
            /*numCharsMinusOne=*/15U,
            /*numTilesMinusOne=*/3U,
            /*tileWidth=*/1U,
            /*tileHeight=*/1U,
            /*mapWidth=*/2U,
            /*mapHeight=*/2U,
            /*first256CharFill=*/0x55U,
            /*excessCharFill=*/0x00U,
            /*attrFill=*/0x07U, // material=0, color=7
            std::vector<uint16_t>(4U, uint16_t { 0U }));
        QBuffer buf(&ctm5ZeroMat);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(state.charMaterials().empty());
    }
}

void StateImportTest::testVChar64V6PerCharDefAndMetadataChunksValidationAndRejection()
{
    const auto buildBaseProject = [](uint8_t version, uint8_t colorMode, uint8_t v6Flags) {
        StateImport::VChar64Header hdr { };
        std::memcpy(hdr.id, "VChar", 5);
        hdr.version = version;
        hdr.vic_res = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        hdr.num_chars = qToLittleEndian<quint16>(256U);
        hdr.tile_width = 2U;
        hdr.tile_height = 2U;
        hdr.char_interleaved = 1U;
        hdr.color_mode = colorMode;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(2U);
        hdr.export_features = static_cast<uint8_t>(State::EXPORT_FEATURE_CHARSET);
        hdr.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext = makeV5ExtHeader(1U, 1U, 4U, 4U);
        if (version >= 6U) {
            ext.reserved[0] = 1U;
            ext.reserved[1] = 0U;
            qToLittleEndian<quint16>(0x4C00U, &ext.reserved[2]);
            ext.reserved[4] = v6Flags;
        }

        QByteArray out;
        out.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        out.append(reinterpret_cast<const char*>(&ext), static_cast<qsizetype>(sizeof(ext)));
        out.append(256 * 8, static_cast<char>(0x33U)); // charset
        out.append(4, static_cast<char>(0x0BU)); // tile colors
        out.append(4 * 4, static_cast<char>(0x00U)); // arbitrary 2x2 tile table (4 tiles * 4 chars)
        out.append(4, static_cast<char>(0x00U)); // map
        out.append(4, static_cast<char>(0x0BU)); // color map
        return out;
    };

    const auto appendChunk = [](QByteArray& out, const char fourcc[4], const QByteArray& payload) {
        out.append(fourcc, 4);
        std::array<uint8_t, 4> lenBytes { };
        qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), lenBytes.data());
        out.append(reinterpret_cast<const char*>(lenBytes.data()), 4);
        out.append(payload);
    };

    // 1. color_mode == 3 rejected on v5 (HeaderOutOfBounds).
    {
        QByteArray badV5 = buildBaseProject(5U, 3U, 0U);
        QBuffer buf(&badV5);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2. color_mode == 3 accepted on v6 even without CHCL chunk -> defaults retained.
    {
        QByteArray v6NoChcl = buildBaseProject(6U, 3U, 0U);
        QBuffer buf(&v6NoChcl);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], State::TILE_COLORS_DEFAULT);
        QVERIFY(!state.hasNonDefaultCharColors());
    }

    // 3. Valid CHCL + CHMT (count == 0 with export flag & custom addr) + TLTG (count == 0) + TLNM.
    {
        QByteArray v6 = buildBaseProject(6U, 3U, StateImport::kV6FlagHasMetadataChunks);

        QByteArray chcl;
        appendCtm9Le16(chcl, 4U);
        chcl.append(static_cast<char>(0xF2U)); // masked -> 2
        chcl.append(static_cast<char>(0x05U));
        chcl.append(static_cast<char>(0x0EU));
        chcl.append(static_cast<char>(0x09U));
        chcl.append(static_cast<char>(0U)); // has_screen_colors = 0
        appendChunk(v6, "CHCL", chcl);

        QByteArray chmt;
        chmt.append(static_cast<char>(1U)); // export_enabled = 1
        appendCtm9Le16(chmt, 0x6200U); // custom address_materials
        appendCtm9Le16(chmt, 0U); // count == 0 allowed
        appendChunk(v6, "CHMT", chmt);

        QByteArray tltg;
        tltg.append(static_cast<char>(1U)); // export_enabled = 1
        appendCtm9Le16(tltg, 0x6600U); // custom address_tile_tags
        appendCtm9Le16(tltg, 0U); // count == 0 allowed
        appendChunk(v6, "TLTG", tltg);

        QByteArray tlnm;
        appendCtm9Le16(tlnm, 2U);
        const QByteArray name0("  Hero\x02  ");
        appendCtm9Le16(tlnm, static_cast<uint16_t>(name0.size()));
        tlnm.append(name0);
        appendCtm9Le16(tlnm, 0U);
        appendChunk(v6, "TLNM", tlnm);

        QBuffer buf(&v6);
        State state;
        const auto res = StateImport::loadVChar64(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(v6.size()));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 2U });
        QCOMPARE(state.charColors()[1], uint8_t { 5U });
        QCOMPARE(state.charColors()[2], uint8_t { 14U });
        QCOMPARE(state.charColors()[3], uint8_t { 9U });
        QCOMPARE(state.charColors()[4], State::TILE_COLORS_DEFAULT);
        QVERIFY(state.charMaterials().empty());
        QVERIFY(state.tileTags().empty());
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QCOMPARE(state.exportProperties().addresses[6], uint16_t { 0x6200U });
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(state.exportProperties().addresses[7], uint16_t { 0x6600U });
        QCOMPARE(state.getTileName(0), QStringLiteral("Hero"));
        QVERIFY(state.getTileName(1).isEmpty());
    }

    // 4. Adversarial malformed/OOB chunks must be rejected leaving seeded State untouched.
    const auto assertChunkRejected = [&](const char fourcc[4], const QByteArray& badPayload) {
        QByteArray v6 = buildBaseProject(6U, 3U, StateImport::kV6FlagHasMetadataChunks);
        appendChunk(v6, fourcc, badPayload);
        State seeded;
        QVERIFY(seeded.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 4U })));
        QBuffer buf(&v6);
        const auto res = StateImport::loadVChar64(seeded, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(seeded.mapSize(), QSize(3, 3));
        QCOMPARE(seeded.map(), State::MapBuffer(9U, uint16_t { 4U }));
    };

    // CHCL: count == 0, count > 256, has_screen_colors == 2, truncated screen colors, trailing byte
    {
        QByteArray p;
        appendCtm9Le16(p, 0U);
        p.append(static_cast<char>(0U));
        assertChunkRejected("CHCL", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 257U);
        p.append(257, static_cast<char>(1U));
        p.append(static_cast<char>(0U));
        assertChunkRejected("CHCL", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 2U);
        p.append(2, static_cast<char>(1U));
        p.append(static_cast<char>(2U)); // invalid has_screen_colors
        assertChunkRejected("CHCL", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 2U);
        p.append(2, static_cast<char>(1U));
        p.append(static_cast<char>(1U));
        p.append(1, static_cast<char>(0x10U)); // truncated (needs 2)
        assertChunkRejected("CHCL", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 2U);
        p.append(2, static_cast<char>(1U));
        p.append(static_cast<char>(0U));
        p.append(static_cast<char>(0xFFU)); // trailing garbage
        assertChunkRejected("CHCL", p);
    }

    // CHMT: bad export flag, count > 256, trailing byte
    {
        QByteArray p;
        p.append(static_cast<char>(2U));
        appendCtm9Le16(p, 0x5400U);
        appendCtm9Le16(p, 0U);
        assertChunkRejected("CHMT", p);
    }
    {
        QByteArray p;
        p.append(static_cast<char>(0U));
        appendCtm9Le16(p, 0x5400U);
        appendCtm9Le16(p, 257U);
        p.append(257, static_cast<char>(1U));
        assertChunkRejected("CHMT", p);
    }
    {
        QByteArray p;
        p.append(static_cast<char>(0U));
        appendCtm9Le16(p, 0x5400U);
        appendCtm9Le16(p, 1U);
        p.append(2, static_cast<char>(1U)); // trailing byte
        assertChunkRejected("CHMT", p);
    }

    // TLTG: bad export flag, count > num_tiles (4), truncated
    {
        QByteArray p;
        p.append(static_cast<char>(2U));
        appendCtm9Le16(p, 0x5800U);
        appendCtm9Le16(p, 0U);
        assertChunkRejected("TLTG", p);
    }
    {
        QByteArray p;
        p.append(static_cast<char>(0U));
        appendCtm9Le16(p, 0x5800U);
        appendCtm9Le16(p, 5U); // > 4 tiles
        p.append(5, static_cast<char>(1U));
        assertChunkRejected("TLTG", p);
    }
    {
        QByteArray p;
        p.append(static_cast<char>(0U));
        appendCtm9Le16(p, 0x5800U);
        appendCtm9Le16(p, 2U);
        p.append(1, static_cast<char>(1U)); // truncated
        assertChunkRejected("TLTG", p);
    }

    // TLNM: count > num_tiles (4), truncated string, trailing byte
    {
        QByteArray p;
        appendCtm9Le16(p, 5U); // > 4 tiles
        for (int i = 0; i < 5; ++i) {
            appendCtm9Le16(p, 0U);
        }
        assertChunkRejected("TLNM", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 1U);
        appendCtm9Le16(p, 10U);
        p.append("short", 5); // truncated
        assertChunkRejected("TLNM", p);
    }
    {
        QByteArray p;
        appendCtm9Le16(p, 1U);
        appendCtm9Le16(p, 2U);
        p.append("ok", 2);
        p.append(static_cast<char>(0x00U)); // trailing byte
        assertChunkRejected("TLNM", p);
    }
}

void StateImportTest::testCtm4AndCtm5MultiCharColorMode2PerCharDef()
{
    // 1. CTM v4 2x2 expanded tile with color_mode == 2: all 4 sub-chars of each tile have distinct colors.
    {
        StateImport::CTMHeader4 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 4U;
        hdr.colors[0] = 0U;
        hdr.colors[1] = 11U;
        hdr.colors[2] = 12U;
        hdr.colors[3] = 1U;
        hdr.color_mode = 2U; // Per-char foreground color
        hdr.vic_res = 1U; // Multicolor
        hdr.num_chars = qToLittleEndian<quint16>(7U); // 8 chars (2 tiles of 2x2)
        hdr.num_tiles = 1U; // 2 tiles
        hdr.tile_width = 2U;
        hdr.tile_height = 2U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(1U);
        hdr.expanded = 1U;

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(8 * 8, static_cast<char>(0xAAU)); // 8 chars

        // Char attributes: low nibble = color, high nibble = material.
        const std::array<uint8_t, 8> char_attribs = { 0x12U, 0x25U, 0x3AU, 0x4EU, 0x53U, 0x67U, 0x79U, 0x8FU };
        raw.append(reinterpret_cast<const char*>(char_attribs.data()), static_cast<qsizetype>(char_attribs.size()));
        // Cell attributes (2 tiles * 2 * 2 = 8 bytes)
        raw.append(8, static_cast<char>(0x00U));
        // Map (2 bytes: tiles 0 and 1)
        raw.append(static_cast<char>(0U));
        raw.append(static_cast<char>(1U));

        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        for (int c = 0; c < 8; ++c) {
            QCOMPARE(state.charColors()[static_cast<size_t>(c)], static_cast<uint8_t>(char_attribs[static_cast<size_t>(c)] & 0x0FU));
            QCOMPARE(state.getCharMaterial(c), static_cast<uint8_t>((char_attribs[static_cast<size_t>(c)] >> 4U) & 0x0FU));
        }
    }

    // 2. CTM v5 2x2 expanded tile with color_mode == 2 preserves distinct per-char colors.
    {
        StateImport::CTMHeader5 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 5U;
        hdr.colors[0] = 0U;
        hdr.colors[1] = 11U;
        hdr.colors[2] = 12U;
        hdr.colors[3] = 1U;
        hdr.color_mode = 2U;
        hdr.flags = 0x05U; // bit 0: tile system, bit 2: multicolor
        hdr.num_chars = qToLittleEndian<quint16>(7U); // 8 chars
        hdr.num_tiles = qToLittleEndian<quint16>(1U); // 2 tiles
        hdr.tile_width = 2U;
        hdr.tile_height = 2U;
        hdr.map_width = qToLittleEndian<quint16>(2U);
        hdr.map_height = qToLittleEndian<quint16>(1U);

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(8 * 8, static_cast<char>(0x55U)); // 8 chars
        const std::array<uint8_t, 8> char_attribs = { 0x11U, 0x24U, 0x38U, 0x4CU, 0x52U, 0x66U, 0x7AU, 0x8EU };
        raw.append(reinterpret_cast<const char*>(char_attribs.data()), static_cast<qsizetype>(char_attribs.size()));
        // Expanded tile data (2 tiles * 4 cells * 2B LE = 16 bytes)
        for (uint16_t idx = 0U; idx < 8U; ++idx) {
            appendCtm9Le16(raw, idx);
        }
        // Map (2 cells * 2B LE)
        appendCtm9Le16(raw, 0U);
        appendCtm9Le16(raw, 1U);

        QBuffer buf(&raw);
        State state;
        const auto res = StateImport::loadCTM(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        for (int c = 0; c < 8; ++c) {
            QCOMPARE(state.charColors()[static_cast<size_t>(c)], static_cast<uint8_t>(char_attribs[static_cast<size_t>(c)] & 0x0FU));
            QCOMPARE(state.getCharMaterial(c), static_cast<uint8_t>((char_attribs[static_cast<size_t>(c)] >> 4U) & 0x0FU));
        }
    }
}

void StateImportTest::testPreAllocationEofGuardsRejectHugeTruncatedHeaders()
{
    // 1. Tiny truncated CTM v4 claiming 4096x4096 map must fail immediately before allocating map buffer.
    {
        StateImport::CTMHeader4 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 4U;
        hdr.num_chars = qToLittleEndian<quint16>(0U); // 1 char
        hdr.num_tiles = 0U; // 1 tile
        hdr.tile_width = 1U;
        hdr.tile_height = 1U;
        hdr.map_width = qToLittleEndian<quint16>(4096U);
        hdr.map_height = qToLittleEndian<quint16>(4096U);
        hdr.expanded = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(8, '\x00'); // 1 char
        raw.append(1, '\x01'); // 1 char attrib
        raw.append(1, '\x00'); // 1 cell attrib
        // Missing 16,777,216 map bytes!

        CountingBufferDevice dev(raw);
        State state;
        const auto res = StateImport::loadCTM(state, dev);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(raw.size()) * 2);
    }

    // 2. Tiny truncated CTM v5 claiming 4096x4096 map & 1024 tiles must fail before allocating buffers.
    {
        StateImport::CTMHeader5 hdr { };
        std::memcpy(hdr.id, "CTM", 3);
        hdr.version = 5U;
        hdr.flags = 0x01U; // expanded tile system
        hdr.num_chars = qToLittleEndian<quint16>(0U); // 1 char
        hdr.num_tiles = qToLittleEndian<quint16>(1023U); // 1024 tiles
        hdr.tile_width = 4U;
        hdr.tile_height = 4U;
        hdr.map_width = qToLittleEndian<quint16>(4096U);
        hdr.map_height = qToLittleEndian<quint16>(4096U);

        QByteArray raw(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
        raw.append(8, '\x00'); // 1 char
        raw.append(1, '\x01'); // 1 char attrib
        // Missing tile data and 32 MiB map!

        CountingBufferDevice dev(raw);
        State state;
        const auto res = StateImport::loadCTM(state, dev);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(raw.size()) * 2);
    }
}

void StateImportTest::testParseViceSnapshotTruncatedSecondModuleLeavesOutputsUnchanged()
{
    StateImport::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", sizeof(hdr.id));
    hdr.major = 1U;
    hdr.minor = 1U;
    std::memcpy(hdr.machine, "C64", 3);

    QByteArray snap;
    snap.append(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));

    // 1. Valid C64MEM module filled with 0x55 so any premature write would be detectable.
    {
        StateImport::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, "C64MEM", sizeof(mod.moduleName) - 1U);
        const size_t payload_bytes = sizeof(StateImport::VICESnapshotC64Mem);
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_bytes));
        snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        snap.append(static_cast<qsizetype>(payload_bytes), '\x55');
    }

    // 2. Valid CIA2 module followed by a truncated VIC-II module (too small).
    {
        StateImport::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, "CIA2", sizeof(mod.moduleName) - 1U);
        const size_t payload_bytes = sizeof(StateImport::VICESnapshotCIA2);
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_bytes));
        snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        snap.append(static_cast<qsizetype>(payload_bytes), '\x03');
    }
    {
        StateImport::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, "VIC-II", sizeof(mod.moduleName) - 1U);
        constexpr size_t kTruncatedPayload = 16U;
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + kTruncatedPayload));
        snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        snap.append(static_cast<qsizetype>(kTruncatedPayload), '\x11');
    }

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    ram64k->fill(0xAAU);
    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x0CU);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs.fill(0x77U);
    uint16_t charset_addr = 0x2000U;
    uint16_t screen_addr = 0x0400U;

    QBuffer buf(&snap);
    const auto res = StateImport::parseVICESnapshot(
        buf,
        ram64k->data(),
        &charset_addr,
        &screen_addr,
        color_ram.data(),
        vic_regs.data());
    QVERIFY(!res.isOk());
    QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);

    // Every caller output buffer/value must remain untouched on failure.
    QCOMPARE(charset_addr, uint16_t { 0x2000U });
    QCOMPARE(screen_addr, uint16_t { 0x0400U });
    QVERIFY(std::all_of(ram64k->begin(), ram64k->end(), [](uint8_t b) { return b == 0xAAU; }));
    QVERIFY(std::all_of(color_ram.begin(), color_ram.end(), [](uint8_t b) { return b == 0x0CU; }));
    QVERIFY(std::all_of(vic_regs.begin(), vic_regs.end(), [](uint8_t b) { return b == 0x77U; }));
}

void StateImportTest::testViceSnapshotBoundaryAndErrorCases()
{
    auto makePrefix = []() {
        StateImport::VICESnapshotHeader hdr { };
        std::memcpy(hdr.id, "VICE Snapshot File\032", sizeof(hdr.id));
        hdr.major = 1U;
        hdr.minor = 1U;
        std::memcpy(hdr.machine, "C64", 3);
        return QByteArray(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
    };
    auto appendModule = [](QByteArray& dst, const char* name, const QByteArray& payload, uint32_t length_override = 0U) {
        StateImport::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1U);
        const uint32_t total_len = (length_override > 0U)
            ? length_override
            : static_cast<uint32_t>(sizeof(mod) + static_cast<size_t>(payload.size()));
        mod.length = qToLittleEndian<quint32>(total_len);
        dst.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        dst.append(payload);
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t charset_addr = 0U;
    uint16_t screen_addr = 0U;

    // 1. Null output pointer guards return InvalidDimensions.
    {
        QByteArray dummy = makePrefix();
        QBuffer buf(&dummy);
        const auto res1 = StateImport::parseVICESnapshot(
            buf, nullptr, &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res1.isOk());
        QCOMPARE(res1.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res2 = StateImport::parseVICESnapshot(
            buf, ram64k->data(), nullptr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res2.isOk());
        QCOMPARE(res2.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res3 = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, nullptr, color_ram.data(), vic_regs.data());
        QVERIFY(!res3.isOk());
        QCOMPARE(res3.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res4 = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, nullptr, vic_regs.data());
        QVERIFY(!res4.isOk());
        QCOMPARE(res4.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res5 = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), nullptr);
        QVERIFY(!res5.isOk());
        QCOMPARE(res5.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // Build reusable valid C64MEM and VIC-II payloads.
    QByteArray c64mem_payload(static_cast<qsizetype>(sizeof(StateImport::VICESnapshotC64Mem)), '\x2A');
    QByteArray vic2_payload(static_cast<qsizetype>(sizeof(StateImport::VICESnapshotVICII)), '\x00');
    {
        StateImport::VICESnapshotVICII vic { };
        vic.registers[0x18] = 0x14U; // Screen = bank + $0400, Charset = bank + $1000
        vic.color_ram[0] = 0xFEU; // Must be masked to 0x0E
        std::memcpy(vic2_payload.data(), &vic, sizeof(vic));
    }

    // 2. CIA2 v1.0 exact minimum payload (sizeof(VICESnapshotCIA2) - 4) accepted; 1 byte shorter rejected.
    constexpr size_t kMinCia2Bytes = sizeof(StateImport::VICESnapshotCIA2) - 4U;
    {
        QByteArray snap = makePrefix();
        appendModule(snap, "C64MEM", c64mem_payload);
        QByteArray cia2_v10(static_cast<qsizetype>(kMinCia2Bytes), '\x00');
        cia2_v10[0] = static_cast<char>(0x02U); // VIC bank 1 -> base $4000
        appendModule(snap, "CIA2", cia2_v10);
        appendModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x5000U));
        QCOMPARE(screen_addr, static_cast<uint16_t>(0x4400U));
        QCOMPARE(color_ram[0], static_cast<uint8_t>(0x0EU));
        QCOMPARE((*ram64k)[0], static_cast<uint8_t>(0x2AU));
    }
    {
        QByteArray snap = makePrefix();
        appendModule(snap, "C64MEM", c64mem_payload);
        QByteArray cia2_short(static_cast<qsizetype>(kMinCia2Bytes - 1U), '\x00');
        appendModule(snap, "CIA2", cia2_short);
        appendModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 3. Truncated C128MEM module rejected.
    {
        QByteArray snap = makePrefix();
        QByteArray c128_short(64, '\x00');
        appendModule(snap, "C128MEM", c128_short);
        QByteArray cia2_v10(static_cast<qsizetype>(kMinCia2Bytes), '\x00');
        appendModule(snap, "CIA2", cia2_v10);
        appendModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 4. Module declaring length past EOF rejected.
    {
        QByteArray snap = makePrefix();
        appendModule(snap, "UNKNOWN", QByteArray(16, '\x00'), 4096U);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 5. Missing CIA2 or missing VIC-II module rejected.
    {
        QByteArray snap = makePrefix();
        appendModule(snap, "C64MEM", c64mem_payload);
        appendModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
    {
        QByteArray snap = makePrefix();
        appendModule(snap, "C64MEM", c64mem_payload);
        QByteArray cia2_v10(static_cast<qsizetype>(kMinCia2Bytes), '\x00');
        appendModule(snap, "CIA2", cia2_v10);

        QBuffer buf(&snap);
        const auto res = StateImport::parseVICESnapshot(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
}

void StateImportTest::testRawAndPrgBoundaryAndWarningCases()
{
    // 1. Empty 0-byte raw stream -> FileTooSmall without mutating state.
    {
        State state;
        State::CharsetBuffer seed = State::makeDefaultCharsetBuffer(256);
        seed[0] = 0x5AU;
        state.setCharsetBytes(seed.data(), seed.size());

        QByteArray empty;
        QBuffer buf(&empty);
        const auto res = StateImport::loadRaw(state, buf);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x5AU));
    }

    // 2. Non-multiple-of-8 raw stream (13 bytes) -> succeeds with warning, zero-pads remainder.
    {
        State state;
        QByteArray raw(13, '\xA5');
        QBuffer buf(&raw);
        const auto res = StateImport::loadRaw(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(13));
        QCOMPARE(res.value().warnings.size(), 1);
        QVERIFY(res.value().warnings[0].contains(QStringLiteral("not a multiple of 8")));
        QCOMPARE(state.charset()[12], static_cast<uint8_t>(0xA5U));
        QCOMPARE(state.charset()[13], static_cast<uint8_t>(0x00U));
    }

    // 3. Oversized raw stream (2056 bytes > 2048) -> succeeds with truncation warning and reads 2048 bytes.
    {
        State state;
        QByteArray raw(2056, '\x3C');
        QBuffer buf(&raw);
        const auto res = StateImport::loadRaw(state, buf);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(2048));
        QCOMPARE(res.value().warnings.size(), 1);
        QVERIFY(res.value().warnings[0].contains(QStringLiteral("truncated to 2048 bytes")));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>(0x3CU));
    }

    // 4. PRG smaller than 10 bytes (9 bytes) -> FileTooSmall without mutating out_address; 10 bytes -> OK.
    {
        State state;
        QByteArray prg_short(9, '\x01');
        QBuffer buf(&prg_short);
        quint16 load_addr = 0xFFFFU;
        const auto res = StateImport::loadPRG(state, buf, &load_addr);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
        QCOMPARE(load_addr, static_cast<quint16>(0xFFFFU));
    }
    {
        State state;
        QByteArray prg_exact;
        prg_exact.append('\x00');
        prg_exact.append('\x38'); // $3800 LE
        prg_exact.append(8, '\x7E');
        QBuffer buf(&prg_exact);
        quint16 load_addr = 0U;
        const auto res = StateImport::loadPRG(state, buf, &load_addr);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(load_addr, static_cast<quint16>(0x3800U));
        QCOMPARE(res.value().bytesRead, static_cast<qint64>(8));
        QVERIFY(res.value().warnings.isEmpty());
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x7EU));
    }
}

QTEST_GUILESS_MAIN(StateImportTest)
#include "tst_stateimport.moc"
