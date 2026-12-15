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

/**
 * @file tst_stateexport.cpp
 * @brief Headless `QTest` suite verifying `StateExport` formats, C17 validity, and `QSaveFile` atomicity.
 *
 * Tests `.vchar64proj` zeroed-padding and little-endian determinism (even with
 * `0xCD`-dirtied call stacks), raw binary and `.prg` 16-bit load-address headers,
 * 6502 `.s` assembly output, valid non-empty C array codegen (compiled via host C17
 * compiler when available), multi-dot suffix replacement, and `QSaveFile` transactional
 * rollback preserving existing target files on failure.
 */

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtEndian>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/documentimagerenderer.h"
#include "core/fontkerning.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using vchar64::test::FindC17Compiler;
using vchar64::test::ReadWholeFile;
using vchar64::test::VerifyC17SyntaxWithHostCompiler;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void dirtyCallStack()
{
    volatile uint8_t trash[512];
    for (size_t i = 0; i < sizeof(trash); ++i) {
        trash[i] = 0xCDU;
    }
    (void)trash[0];
}

} // namespace

class TestStateExport : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void testSaveVChar64ZeroedReservedEndiannessAndRoundTrip();
    void testSaveVChar64V4EcmRoundTripAndNonDestructiveCharset();
    void testSaveVChar64V5MultiMapRoundTripAndValidation();
    void testSaveVChar64V5NonDestructiveColorMapsAcrossModesAndMasking();
    void testExportFeatureCharColorsRawPrgAsmCAllMapsAndCurrentMapOnly();
    void testCharColorsVsColorsSuffixStrippingNoRegression();
    void testEcmExportsEmit512ByteCharsetAcrossRawPrgAsmC();
    void testSaveRawExactBytes();
    void testSavePrgLittleEndianLoadAddress();
    void testSaveAsmFormatAndCoreAppVersion();
    void testSaveAsmLabelSanitization();
    void testSaveCEmptyBufferRejected();
    void testSaveCBoundarySizesAndIdentifierSanitization();
    void testQuickExportDispatchesExportFormatC();
    void testFilenameFixSuffixMultiDotPreservation();
    void testMapFilenameFixSuffixDottedDirsAndDigitStems();
    void testMultiMapExportsRawPrgAsmCAndCurrentMapOnlyFlag();
    void testQSaveFileFailurePropagationRootSafe();
    void testQSaveFileAtomicityPreservesExistingFileOnAbort();
    void testExportFeatureColorsFormulaicVsArbitrary();
    void testExportFeatureTilesAndFilenameSuffix();
    void testMapExportWidthAuto8BitAnd16BitLe();
    void testDocumentImageRenderer300TileArbitrary2x2();
    void testSaveVChar64V6BitmapRoundTripAndV5BackwardsCompat();
    void testSaveVChar64V6MapNamesChunkRoundTripAndUnknownChunkSkip();
    void testBitmapExportsCharset16BitTilesAndScreenColorsRawPrgAsmC();
    void test32x32ArbitraryV6SaveAndTilesExportRawAsmC();
    void testSaveVChar64V6PerCharDefAndMetadataRoundTripAndV5Compat();
    void testExportPerCharDefColorsMaterialsTileTagsAndNamedTileComments();
    void testSaveVChar64PromotesToV6ForCustomAddresses4();
    void testSaveTilesAsm16AndC16AndStateExportByteCounts();
};

void TestStateExport::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
}

void TestStateExport::testSaveVChar64ZeroedReservedEndiannessAndRoundTrip()
{
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < charset.size(); ++i) {
        charset[i] = static_cast<uint8_t>((i * 29U + 7U) & 0xFFU);
    }
    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
        colors[i] = static_cast<uint8_t>((i * 5U + 1U) & 0x0FU);
    }
    State::MapBuffer mapCells(37U * 19U, 0U);
    for (size_t i = 0; i < mapCells.size(); ++i) {
        mapCells[i] = static_cast<uint16_t>((i * 11U + 3U) & 0xFFU);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 3), 42 }));
    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(37, 19), mapCells));
    state.setPenColorDirect(0, 2U);
    state.setPenColorDirect(1, 5U);
    state.setPenColorDirect(2, 8U);
    state.setPenColorDirect(3, 14U);
    state.setMulticolorModeDirect(true);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::ExportProperties exportProps { };
    exportProps.addresses[0] = 0x3800U;
    exportProps.addresses[1] = 0x4400U;
    exportProps.addresses[2] = 0xD800U;
    exportProps.addresses[3] = 0x4800U;
    exportProps.format = State::EXPORT_FORMAT_C;
    exportProps.features = State::EXPORT_FEATURE_ALL;
    exportProps.mapWidth = State::MapExportWidth::kAuto;
    state.setExportPropertiesDirect(exportProps);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("project.vchar64proj"));

    dirtyCallStack();
    const auto saveRes = StateExport::saveVChar64(state, path);
    QVERIFY(saveRes.isOk());

    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 37LL * 19LL); // 3,758 bytes
    QCOMPARE(saveRes.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));

    const auto byteAt = [&](qsizetype idx) -> uint8_t {
        return static_cast<uint8_t>(raw.at(idx));
    };

    QCOMPARE(raw.left(5), QByteArray("VChar"));
    QCOMPARE(byteAt(5), static_cast<uint8_t>(5U));
    QCOMPARE(byteAt(6), static_cast<uint8_t>(2U));
    QCOMPARE(byteAt(7), static_cast<uint8_t>(5U));
    QCOMPARE(byteAt(8), static_cast<uint8_t>(8U));
    QCOMPARE(byteAt(9), static_cast<uint8_t>(14U));
    QCOMPARE(byteAt(10), static_cast<uint8_t>(1U)); // vic_res
    // num_chars = 256 LE -> {0x00, 0x01}
    QCOMPARE(byteAt(11), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(12), static_cast<uint8_t>(0x01U));
    QCOMPARE(byteAt(13), static_cast<uint8_t>(2U));
    QCOMPARE(byteAt(14), static_cast<uint8_t>(3U));
    QCOMPARE(byteAt(15), static_cast<uint8_t>(42U));
    QCOMPARE(byteAt(16), static_cast<uint8_t>(1U)); // FOREGROUND_COLOR_PER_TILE
    // map_width = 37 LE -> {0x25, 0x00}; map_height = 19 LE -> {0x13, 0x00}
    QCOMPARE(byteAt(17), static_cast<uint8_t>(0x25U));
    QCOMPARE(byteAt(18), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(19), static_cast<uint8_t>(0x13U));
    QCOMPARE(byteAt(20), static_cast<uint8_t>(0x00U));
    // addresses LE: 0x3800, 0x4400, 0xD800
    QCOMPARE(byteAt(21), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(22), static_cast<uint8_t>(0x38U));
    QCOMPARE(byteAt(23), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(24), static_cast<uint8_t>(0x44U));
    QCOMPARE(byteAt(25), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(26), static_cast<uint8_t>(0xD8U));
    QCOMPARE(byteAt(27), static_cast<uint8_t>(State::EXPORT_FEATURE_ALL));
    QCOMPARE(byteAt(28), static_cast<uint8_t>(State::EXPORT_FORMAT_C));
    QCOMPARE(byteAt(29), static_cast<uint8_t>(State::KEYBOARD_MAPPING_ATARI8));
    // Unconditional v5 writes default PEN_BACKGROUND3 (6U) at byte 30 and num_maps (1U) at byte 31.
    QCOMPARE(byteAt(30), static_cast<uint8_t>(6U));
    QCOMPARE(byteAt(31), static_cast<uint8_t>(1U));
    // Bytes 32..47: VChar64V5ExtHeader (layout=0, width=1, num_tiles=42 LE, colors=256 LE, addr_tiles=0x4800 LE, map_width=0, 7 zero reserved).
    QCOMPARE(byteAt(32), static_cast<uint8_t>(0U));
    QCOMPARE(byteAt(33), static_cast<uint8_t>(1U));
    QCOMPARE(byteAt(34), static_cast<uint8_t>(42U));
    QCOMPARE(byteAt(35), static_cast<uint8_t>(0U));
    QCOMPARE(byteAt(36), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(37), static_cast<uint8_t>(0x01U));
    QCOMPARE(byteAt(38), static_cast<uint8_t>(0x00U));
    QCOMPARE(byteAt(39), static_cast<uint8_t>(0x48U));
    QCOMPARE(byteAt(40), static_cast<uint8_t>(0U));
    for (qsizetype idx = 41; idx < 48; ++idx) {
        QCOMPARE(byteAt(idx), static_cast<uint8_t>(0U));
    }

    State reloaded;
    const auto loadRes = StateImport::loadVChar64(reloaded, path);
    QVERIFY(loadRes.isOk());
    QCOMPARE(reloaded.getMapCount(), 1);
    QCOMPARE(reloaded.getMapIndex(), 0);
    QCOMPARE(reloaded.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
    QCOMPARE(reloaded.charset(), state.charset());
    QCOMPARE(reloaded.tileColors(), state.tileColors());
    QCOMPARE(reloaded.mapSize(), state.mapSize());
    QCOMPARE(reloaded.map(), state.map());
    QCOMPARE(reloaded.colorMaps(), state.colorMaps());
    QCOMPARE(reloaded.colorMap(), state.colorMap());
    QCOMPARE(reloaded.tileProperties(), state.tileProperties());
    QCOMPARE(reloaded.isMulticolorMode(), state.isMulticolorMode());
    QCOMPARE(reloaded.getForegroundColorMode(), state.getForegroundColorMode());
    QCOMPARE(reloaded.exportProperties(), state.exportProperties());
    QCOMPARE(reloaded.getKeyboardMapping(), state.getKeyboardMapping());
    for (int pen = 0; pen < 4; ++pen) {
        QCOMPARE(reloaded.getGlobalColorForPen(pen), state.getGlobalColorForPen(pen));
    }
}

void TestStateExport::testSaveVChar64V4EcmRoundTripAndNonDestructiveCharset()
{
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < charset.size(); ++i) {
        charset[i] = static_cast<uint8_t>((i * 41U + 13U) & 0xFFU);
    }
    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
        colors[i] = static_cast<uint8_t>((i * 3U + 2U) & 0x0FU);
    }
    State::MapBuffer mapCells(10U * 8U, 0U);
    for (size_t i = 0; i < mapCells.size(); ++i) {
        mapCells[i] = static_cast<uint16_t>((i * 7U + 1U) & 0xFFU);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(10, 8), mapCells));
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setPenColorDirect(State::PEN_BACKGROUND, 1U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 7U);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::ExportProperties exportProps { };
    exportProps.addresses[0] = 0x2000U;
    exportProps.addresses[1] = 0x2800U;
    exportProps.addresses[2] = 0xD800U;
    exportProps.format = State::EXPORT_FORMAT_ASM;
    exportProps.features = State::EXPORT_FEATURE_ALL;
    state.setExportPropertiesDirect(exportProps);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("ecm_project.vchar64proj"));

    dirtyCallStack();
    const auto saveRes = StateExport::saveVChar64(state, path);
    QVERIFY(saveRes.isOk());
    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 80LL); // 2,512 bytes
    QCOMPARE(saveRes.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));
    QCOMPARE(static_cast<uint8_t>(raw.at(5)), static_cast<uint8_t>(5U));
    QCOMPARE(static_cast<uint8_t>(raw.at(10)), static_cast<uint8_t>(2U));
    QCOMPARE(static_cast<uint8_t>(raw.at(30)), static_cast<uint8_t>(7U));
    QCOMPARE(static_cast<uint8_t>(raw.at(31)), static_cast<uint8_t>(1U));

    State reloaded;
    const auto loadRes = StateImport::loadVChar64(reloaded, path);
    QVERIFY(loadRes.isOk());
    QCOMPARE(reloaded.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        QCOMPARE(reloaded.getGlobalColorForPen(pen), state.getGlobalColorForPen(pen));
    }
    QCOMPARE(reloaded.charset(), state.charset());
    QCOMPARE(reloaded.tileColors(), state.tileColors());
    QCOMPARE(reloaded.mapSize(), state.mapSize());
    QCOMPARE(reloaded.map(), state.map());
    QCOMPARE(reloaded.colorMaps(), state.colorMaps());
    QCOMPARE(reloaded.tileProperties(), state.tileProperties());
    QCOMPARE(reloaded.getForegroundColorMode(), state.getForegroundColorMode());
    QCOMPARE(reloaded.exportProperties(), state.exportProperties());
    QCOMPARE(reloaded.getKeyboardMapping(), state.getKeyboardMapping());

    // Setting EXPORT_FEATURE_ECM_FULL_CHARSET (bit 3) and EXPORT_FEATURE_CURRENT_MAP_ONLY (bit 4)
    // persists in unconditional v5 across mode switches.
    exportProps.features = State::EXPORT_FEATURE_V5_VALID_MASK;
    state.setExportPropertiesDirect(exportProps);
    const QString fullEcmPath = tempDir.filePath(QStringLiteral("ecm_full_flag.vchar64proj"));
    dirtyCallStack();
    QVERIFY(StateExport::saveVChar64(state, fullEcmPath).isOk());
    const QByteArray fullEcmRaw = ReadWholeFile(fullEcmPath);
    QCOMPARE(static_cast<uint8_t>(fullEcmRaw.at(27)), static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK));

    State reloadedFullEcm;
    QVERIFY(StateImport::loadVChar64(reloadedFullEcm, fullEcmPath).isOk());
    QCOMPARE(reloadedFullEcm.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));

    // Switching back to Hi-Res still emits v5, preserving $D024 (7U), num_maps (1U), and bit 3/4 flags.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    const QString v5HiresPath = tempDir.filePath(QStringLiteral("hires_again.vchar64proj"));
    dirtyCallStack();
    QVERIFY(StateExport::saveVChar64(state, v5HiresPath).isOk());
    const QByteArray v5HiresRaw = ReadWholeFile(v5HiresPath);
    QCOMPARE(static_cast<uint8_t>(v5HiresRaw.at(5)), static_cast<uint8_t>(5U));
    QCOMPARE(static_cast<uint8_t>(v5HiresRaw.at(10)), static_cast<uint8_t>(0U));
    QCOMPARE(static_cast<uint8_t>(v5HiresRaw.at(27)), static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
    QCOMPARE(static_cast<uint8_t>(v5HiresRaw.at(30)), static_cast<uint8_t>(7U));
    QCOMPARE(static_cast<uint8_t>(v5HiresRaw.at(31)), static_cast<uint8_t>(1U));
}

void TestStateExport::testSaveVChar64V5MultiMapRoundTripAndValidation()
{
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < charset.size(); ++i) {
        charset[i] = static_cast<uint8_t>((i * 17U + 9U) & 0xFFU);
    }
    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < colors.size(); ++i) {
        colors[i] = static_cast<uint8_t>((i * 7U + 2U) & 0x0FU);
    }

    std::vector<State::MapBuffer> maps(3U, State::MapBuffer(20U, 0U));
    std::vector<State::ColorMapBuffer> colorMaps(3U, State::ColorMapBuffer(20U, 0U));
    for (size_t mapIdx = 0; mapIdx < maps.size(); ++mapIdx) {
        for (size_t cell = 0; cell < maps[mapIdx].size(); ++cell) {
            maps[mapIdx][cell] = static_cast<uint16_t>(mapIdx * 0x40U + cell);
            colorMaps[mapIdx][cell] = static_cast<uint8_t>((mapIdx * 5U + cell) & 0x0FU);
        }
    }

    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(5, 4), maps, colorMaps));
    state.setMapIndex(2);
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 12U);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    State::ExportProperties exportProps { };
    exportProps.addresses[0] = 0x2000U;
    exportProps.addresses[1] = 0x4000U;
    exportProps.addresses[2] = 0xD800U;
    exportProps.format = State::EXPORT_FORMAT_ASM;
    exportProps.features = State::EXPORT_FEATURE_V5_VALID_MASK;
    state.setExportPropertiesDirect(exportProps);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("multimap_3.vchar64proj"));

    dirtyCallStack();
    const auto saveRes = StateExport::saveVChar64(state, path);
    QVERIFY(saveRes.isOk());
    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 3LL * 20LL); // 2,472 bytes
    QCOMPARE(saveRes.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));
    QCOMPARE(static_cast<uint8_t>(raw.at(5)), static_cast<uint8_t>(5U));
    QCOMPARE(static_cast<uint8_t>(raw.at(10)), static_cast<uint8_t>(2U));
    QCOMPARE(static_cast<uint8_t>(raw.at(16)), static_cast<uint8_t>(2U));
    QCOMPARE(static_cast<uint8_t>(raw.at(27)), static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
    QCOMPARE(static_cast<uint8_t>(raw.at(30)), static_cast<uint8_t>(12U));
    QCOMPARE(static_cast<uint8_t>(raw.at(31)), static_cast<uint8_t>(3U));

    State reloaded;
    QVERIFY(StateImport::loadVChar64(reloaded, path).isOk());
    QCOMPARE(reloaded.getMapCount(), 3);
    QCOMPARE(reloaded.getMapIndex(), 0);
    QCOMPARE(reloaded.maps(), state.maps());
    QCOMPARE(reloaded.colorMaps(), state.colorMaps());
    QCOMPARE(reloaded.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(reloaded.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(reloaded.getGlobalColorForPen(State::PEN_BACKGROUND3), 12);
    QCOMPARE(reloaded.exportProperties(), state.exportProperties());

    // Round-trip 255 maps (2x2 each)
    std::vector<State::MapBuffer> maxMaps(
        static_cast<size_t>(State::kMaxMaps),
        State::MapBuffer(4U, 0U));
    std::vector<State::ColorMapBuffer> maxColorMaps(
        static_cast<size_t>(State::kMaxMaps),
        State::ColorMapBuffer(4U, 0U));
    for (size_t mapIdx = 0; mapIdx < maxMaps.size(); ++mapIdx) {
        for (size_t cell = 0; cell < 4U; ++cell) {
            maxMaps[mapIdx][cell] = static_cast<uint16_t>((mapIdx + cell * 3U) & 0xFFU);
            maxColorMaps[mapIdx][cell] = static_cast<uint8_t>((mapIdx * 7U + cell) & 0x0FU);
        }
    }

    State maxState;
    QVERIFY(maxState.assignImportedBuffers(charset, colors, QSize(2, 2), maxMaps, maxColorMaps));
    const QString maxPath = tempDir.filePath(QStringLiteral("multimap_255.vchar64proj"));

    dirtyCallStack();
    const auto saveMaxRes = StateExport::saveVChar64(maxState, maxPath);
    QVERIFY(saveMaxRes.isOk());
    constexpr qint64 kExpectedMaxBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 255LL * 4LL); // 4,392 bytes
    QCOMPARE(saveMaxRes.value(), kExpectedMaxBytes);

    const QByteArray maxRaw = ReadWholeFile(maxPath);
    QCOMPARE(static_cast<uint8_t>(maxRaw.at(31)), static_cast<uint8_t>(255U));

    State reloadedMax;
    QVERIFY(StateImport::loadVChar64(reloadedMax, maxPath).isOk());
    QCOMPARE(reloadedMax.getMapCount(), 255);
    QCOMPARE(reloadedMax.maps(), maxState.maps());
    QCOMPARE(reloadedMax.colorMaps(), maxState.colorMaps());
}

void TestStateExport::testSaveVChar64V5NonDestructiveColorMapsAcrossModesAndMasking()
{
    State state;
    std::vector<State::MapBuffer> maps = {
        State::MapBuffer(20U, 0x20U),
        State::MapBuffer(20U, 0x21U),
    };
    std::vector<State::ColorMapBuffer> expectedColorMaps = {
        State::ColorMapBuffer(20U, 0U),
        State::ColorMapBuffer(20U, 0U),
    };
    for (size_t cell = 0; cell < 20U; ++cell) {
        expectedColorMaps[0][cell] = static_cast<uint8_t>((cell + 1U) & 0x0FU);
        expectedColorMaps[1][cell] = static_cast<uint8_t>((15U - (cell % 15U)) & 0x0FU);
    }

    QVERIFY(state.replaceMaps(QSize(5, 4), maps, expectedColorMaps));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const auto verifyDiskColorTailMasked = [](const QByteArray& raw, qsizetype expectedTailBytes) {
        QCOMPARE(raw.size(), static_cast<qsizetype>(32 + 16 + 2048 + 256) + expectedTailBytes * 2);
        const qsizetype tailStart = raw.size() - expectedTailBytes;
        for (qsizetype i = tailStart; i < raw.size(); ++i) {
            QVERIFY(static_cast<uint8_t>(raw.at(i)) <= 0x0FU);
        }
    };

    // 1. Switch temporarily to FOREGROUND_COLOR_GLOBAL and save -> reload -> colorMaps preserved!
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    const QString globalPath = tempDir.filePath(QStringLiteral("nondestructive_global.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, globalPath).isOk());
    verifyDiskColorTailMasked(ReadWholeFile(globalPath), 40);

    State reloadedGlobal;
    QVERIFY(StateImport::loadVChar64(reloadedGlobal, globalPath).isOk());
    QCOMPARE(reloadedGlobal.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(reloadedGlobal.colorMaps(), expectedColorMaps);

    // 2. Switch to FOREGROUND_COLOR_PER_TILE, save -> reload -> colorMaps still intact,
    //    and switching back to FOREGROUND_COLOR_PER_CHAR restores exact cell colors.
    reloadedGlobal.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    const QString perTilePath = tempDir.filePath(QStringLiteral("nondestructive_pertile.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(reloadedGlobal, perTilePath).isOk());
    verifyDiskColorTailMasked(ReadWholeFile(perTilePath), 40);

    State reloadedPerTile;
    QVERIFY(StateImport::loadVChar64(reloadedPerTile, perTilePath).isOk());
    QCOMPARE(reloadedPerTile.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
    QCOMPARE(reloadedPerTile.colorMaps(), expectedColorMaps);

    reloadedPerTile.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(reloadedPerTile.colorMaps(), expectedColorMaps);
}

void TestStateExport::testExportFeatureCharColorsRawPrgAsmCAllMapsAndCurrentMapOnly()
{
    State state;
    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer();
    state.setTileColorsDirect(tileColors.data(), tileColors.size());

    std::vector<State::MapBuffer> maps = {
        { 0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U },
        { 0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U },
        { 0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U },
    };
    std::vector<State::ColorMapBuffer> colorMaps = {
        { 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U },
        { 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU },
        { 0x0DU, 0x0EU, 0x0FU, 0x01U, 0x02U, 0x03U },
    };
    QVERIFY(state.replaceMaps(QSize(3, 2), maps, colorMaps));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setMapIndex(1);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const auto expectedBytes = [](const State::ColorMapBuffer& buf) {
        return QByteArray(reinterpret_cast<const char*>(buf.data()), static_cast<qsizetype>(buf.size()));
    };

    // 1. All maps (EXPORT_FEATURE_ALL | EXPORT_FEATURE_CHAR_COLORS, bit 4 clear)
    {
        State::ExportProperties props { };
        props.addresses[0] = 0x3800U;
        props.addresses[1] = 0x4400U;
        props.addresses[2] = 0xD800U;
        props.features = State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CHAR_COLORS;

        // RAW
        props.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("game.raw")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("game-charset.raw"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("game-colors.raw"))).size(), 256);
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-char-colors.raw"))));
        for (int i = 0; i < 3; ++i) {
            const QString mapPath = tempDir.filePath(QStringLiteral("game-map0%1.raw").arg(i + 1));
            const QString ccPath = tempDir.filePath(QStringLiteral("game-char-colors0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(mapPath));
            QVERIFY(QFileInfo::exists(ccPath));
            QCOMPARE(ReadWholeFile(ccPath), expectedBytes(state.colorMapAt(i)));
        }

        // PRG
        props.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(tempDir.filePath(QStringLiteral("game.prg")), props).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("game-colors.prg"))).size(), 258);
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-char-colors.prg"))));
        for (int i = 0; i < 3; ++i) {
            const QString ccPath = tempDir.filePath(QStringLiteral("game-char-colors0%1.prg").arg(i + 1));
            const QByteArray raw = ReadWholeFile(ccPath);
            QCOMPARE(raw.size(), static_cast<qsizetype>(8));
            QCOMPARE(static_cast<uint8_t>(raw.at(0)), static_cast<uint8_t>(0x00U));
            QCOMPARE(static_cast<uint8_t>(raw.at(1)), static_cast<uint8_t>(0xD8U));
            QCOMPARE(raw.mid(2), expectedBytes(state.colorMapAt(i)));
        }

        // ASM
        props.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(tempDir.filePath(QStringLiteral("game.s")), props).isOk());
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-char-colors.s"))));
        for (int i = 0; i < 3; ++i) {
            const QString ccPath = tempDir.filePath(QStringLiteral("game-char-colors0%1.s").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(ccPath));
            QVERIFY(text.contains(QStringLiteral("char_colors0%1\n").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("CHAR_COLORS0%1_COUNT = 6").arg(i + 1)));
        }

        // C (including strict C17 syntax compile check)
        props.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(tempDir.filePath(QStringLiteral("game.c")), props).isOk());
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-char-colors.c"))));
        const QString compiler = FindC17Compiler();
        QStringList cPaths;
        for (int i = 0; i < 3; ++i) {
            const QString ccPath = tempDir.filePath(QStringLiteral("game-char-colors0%1.c").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(ccPath));
            QVERIFY(text.contains(QStringLiteral("const uint8_t char_colors0%1[6]").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("#define CHAR_COLORS0%1_COUNT 6").arg(i + 1)));
            cPaths.append(ccPath);
        }
        VerifyC17SyntaxWithHostCompiler(compiler, cPaths);
    }

    // 2. Current map only (EXPORT_FEATURE_CHAR_COLORS | EXPORT_FEATURE_CURRENT_MAP_ONLY, active mapIndex = 1)
    {
        State::ExportProperties props { };
        props.addresses[2] = 0xD800U;
        props.features = State::EXPORT_FEATURE_CHAR_COLORS | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;

        // RAW
        props.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("cur.raw")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors.raw"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors01.raw"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-char-colors.raw"))), expectedBytes(state.colorMapAt(1)));

        // PRG
        props.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(tempDir.filePath(QStringLiteral("cur.prg")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors.prg"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors01.prg"))));
        const QByteArray curPrg = ReadWholeFile(tempDir.filePath(QStringLiteral("cur-char-colors.prg")));
        QCOMPARE(static_cast<uint8_t>(curPrg.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(curPrg.at(1)), static_cast<uint8_t>(0xD8U));
        QCOMPARE(curPrg.mid(2), expectedBytes(state.colorMapAt(1)));

        // ASM
        props.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(tempDir.filePath(QStringLiteral("cur.s")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors.s"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors01.s"))));
        const QString asmText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-char-colors.s"))));
        QVERIFY(asmText.contains(QStringLiteral("char_colors\n")));
        QVERIFY(asmText.contains(QStringLiteral("CHAR_COLORS_COUNT = 6")));

        // C
        props.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(tempDir.filePath(QStringLiteral("cur.c")), props).isOk());
        const QString curCPath = tempDir.filePath(QStringLiteral("cur-char-colors.c"));
        QVERIFY(QFileInfo::exists(curCPath));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-char-colors01.c"))));
        const QString cText = QString::fromUtf8(ReadWholeFile(curCPath));
        QVERIFY(cText.contains(QStringLiteral("const uint8_t char_colors[6]")));
        QVERIFY(cText.contains(QStringLiteral("#define CHAR_COLORS_COUNT 6")));
        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), curCPath);
    }

    // 3. Quick Export (State::export_()) updates cur-map / cur-char-colors when active map changes
    {
        State::ExportProperties props { };
        props.format = State::EXPORT_FORMAT_RAW;
        props.features = State::EXPORT_FEATURE_CHAR_COLORS | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;
        state.setExportPropertiesDirect(props);

        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("quick.raw")), props).isOk());
        QVERIFY(QFile::remove(tempDir.filePath(QStringLiteral("quick-char-colors.raw"))));

        state.setMapIndex(2);
        QVERIFY(state.export_().isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("quick-char-colors.raw"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("quick-char-colors01.raw"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("quick-char-colors.raw"))), expectedBytes(state.colorMapAt(2)));
    }
}

void TestStateExport::testCharColorsVsColorsSuffixStrippingNoRegression()
{
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level.raw"), State::EXPORT_FEATURE_CHAR_COLORS),
        QStringLiteral("level-char-colors.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level.raw"), State::EXPORT_FEATURE_COLORS),
        QStringLiteral("level-colors.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-char-colors.bin"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("level-map.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-char-colors.bin"), State::EXPORT_FEATURE_COLORS),
        QStringLiteral("level-colors.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-colors.bin"), State::EXPORT_FEATURE_CHAR_COLORS),
        QStringLiteral("level-char-colors.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v2-char-colors03.s"), State::EXPORT_FEATURE_CHARSET),
        QStringLiteral("/tmp/dir.v1/level.v2-charset.s"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level-char-colors100"), State::EXPORT_FEATURE_CHAR_COLORS),
        QStringLiteral("/tmp/dir.v1/level-char-colors"));
    // Regression guard: user's "-char" stem must NOT be stripped!
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("my-char.raw"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("my-char-map.raw"));

    // mapFilenameFixSuffix for both EXPORT_FEATURE_MAP and EXPORT_FEATURE_CHAR_COLORS
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v2.bin"), 0, 3, State::EXPORT_FEATURE_MAP),
        QStringLiteral("/tmp/dir.v1/level.v2-map01.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v2.bin"), 0, 3, State::EXPORT_FEATURE_CHAR_COLORS),
        QStringLiteral("/tmp/dir.v1/level.v2-char-colors01.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v2-char-colors02.bin"), 2, 3, State::EXPORT_FEATURE_CHAR_COLORS),
        QStringLiteral("/tmp/dir.v1/level.v2-char-colors03.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level-char-colors02.bin"), 1, 3, State::EXPORT_FEATURE_MAP),
        QStringLiteral("level-map02.bin"));
}

void TestStateExport::testEcmExportsEmit512ByteCharsetAcrossRawPrgAsmC()
{
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE); ++i) {
        charset[i] = static_cast<uint8_t>((i * 13U + 5U) & 0xFFU);
    }
    charset[0] = 0xA5U;
    charset[511] = 0x5AU;
    for (size_t i = static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE); i < charset.size(); ++i) {
        charset[i] = 0xEEU;
    }
    state.setCharsetBytes(charset.data(), charset.size());

    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE));

    State::ExportProperties props { };
    props.addresses[0] = 0x2000U;
    props.features = State::EXPORT_FEATURE_CHARSET;

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. RAW (512 bytes)
    {
        const QString basePath = tempDir.filePath(QStringLiteral("ecm.raw"));
        QVERIFY(state.exportRaw(basePath, props).isOk());
        const QByteArray disk = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm-charset.raw")));
        QCOMPARE(disk.size(), 512);
        QVERIFY(std::memcmp(disk.constData(), charset.data(), 512U) == 0);
    }

    // 2. PRG (2-byte LE address 0x2000 + 512 bytes = 514 bytes)
    {
        const QString basePath = tempDir.filePath(QStringLiteral("ecm.prg"));
        QVERIFY(state.exportPRG(basePath, props).isOk());
        const QByteArray disk = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm-charset.prg")));
        QCOMPARE(disk.size(), 514);
        QCOMPARE(static_cast<uint8_t>(disk.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(disk.at(1)), static_cast<uint8_t>(0x20U));
        QVERIFY(std::memcmp(disk.constData() + 2, charset.data(), 512U) == 0);
    }

    // 3. ASM (32 .byte lines of 16 bytes = 512 bytes)
    {
        const QString basePath = tempDir.filePath(QStringLiteral("ecm.s"));
        QVERIFY(state.exportAsm(basePath, props).isOk());
        const QString asmText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm-charset.s"))));
        QVERIFY(asmText.contains(QStringLiteral("; Total bytes: 512")));
        QVERIFY(asmText.contains(QStringLiteral("CHARSET_COUNT = 512")));

        int byteLineCount = 0;
        int decodedByteCount = 0;
        for (const QString& line : asmText.split(QLatin1Char('\n'))) {
            if (line.startsWith(QStringLiteral(".byte "))) {
                ++byteLineCount;
                const QString hexPart = line.section(QLatin1Char('\t'), 0, 0).mid(6);
                decodedByteCount += static_cast<int>(hexPart.split(QLatin1Char(',')).size());
            }
        }
        QCOMPARE(byteLineCount, 32);
        QCOMPARE(decodedByteCount, 512);
    }

    // 4. C (const uint8_t charset[512] + strict ISO C17 syntax check when compiler present)
    {
        const QString basePath = tempDir.filePath(QStringLiteral("ecm.c"));
        QVERIFY(state.exportC(basePath, props).isOk());
        const QString cFilePath = tempDir.filePath(QStringLiteral("ecm-charset.c"));
        const QString cText = QString::fromUtf8(ReadWholeFile(cFilePath));
        QVERIFY(cText.contains(QStringLiteral("#define CHARSET_COUNT 512\n")));
        QVERIFY(cText.contains(QStringLiteral("const uint8_t charset[512] = {")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), cFilePath);
    }

    // 5. Map & Colors exports remain full size (mapSize + 256 tile colors) in ECM.
    {
        State::ExportProperties mapAndColorProps = props;
        mapAndColorProps.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_COLORS;
        const QString basePath = tempDir.filePath(QStringLiteral("ecm_mc.raw"));
        QVERIFY(state.exportRaw(basePath, mapAndColorProps).isOk());
        const QByteArray mapRaw = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_mc-map.raw")));
        const QByteArray colorsRaw = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_mc-colors.raw")));
        QCOMPARE(mapRaw.size(), static_cast<qsizetype>(state.map().size()));
        QCOMPARE(colorsRaw.size(), State::kLegacyTileColorsCount);
    }

    // 6. Optional full 256-char (2,048-byte) ECM export for split-screen programs across RAW/PRG/ASM/C and Quick Export.
    {
        State::ExportProperties fullProps = props;
        fullProps.features = State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_ECM_FULL_CHARSET;
        QCOMPARE(state.exportCharsetByteCount(fullProps), static_cast<size_t>(State::CHAR_BUFFER_SIZE));

        const QString rawBase = tempDir.filePath(QStringLiteral("ecm_full.raw"));
        QVERIFY(state.exportRaw(rawBase, fullProps).isOk());
        const QByteArray rawDisk = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_full-charset.raw")));
        QCOMPARE(rawDisk.size(), 2048);
        QVERIFY(std::memcmp(rawDisk.constData(), charset.data(), 2048U) == 0);

        const QString prgBase = tempDir.filePath(QStringLiteral("ecm_full.prg"));
        QVERIFY(state.exportPRG(prgBase, fullProps).isOk());
        const QByteArray prgDisk = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_full-charset.prg")));
        QCOMPARE(prgDisk.size(), 2050);
        QVERIFY(std::memcmp(prgDisk.constData() + 2, charset.data(), 2048U) == 0);

        const QString asmBase = tempDir.filePath(QStringLiteral("ecm_full.s"));
        QVERIFY(state.exportAsm(asmBase, fullProps).isOk());
        const QString asmText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_full-charset.s"))));
        QVERIFY(asmText.contains(QStringLiteral("; Total bytes: 2048")));
        QVERIFY(asmText.contains(QStringLiteral("CHARSET_COUNT = 2048")));
        QVERIFY(asmText.contains(QStringLiteral("$ee,$ee,$ee,$ee")));

        const QString cBase = tempDir.filePath(QStringLiteral("ecm_full.c"));
        QVERIFY(state.exportC(cBase, fullProps).isOk());
        const QString cText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_full-charset.c"))));
        QVERIFY(cText.contains(QStringLiteral("#define CHARSET_COUNT 2048\n")));
        QVERIFY(cText.contains(QStringLiteral("const uint8_t charset[2048] = {")));

        // Verify Quick Export (`export_()`) honors persisted `EXPORT_FEATURE_ECM_FULL_CHARSET`.
        fullProps.format = State::EXPORT_FORMAT_RAW;
        state.setExportPropertiesDirect(fullProps);
        QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
        const QString quickBase = tempDir.filePath(QStringLiteral("ecm_quick.raw"));
        QVERIFY(state.exportRaw(quickBase, fullProps).isOk());
        QVERIFY(QFile::remove(tempDir.filePath(QStringLiteral("ecm_quick-charset.raw"))));
        QVERIFY(state.export_().isOk());
        const QByteArray quickDisk = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_quick-charset.raw")));
        QCOMPARE(quickDisk.size(), 2048);
        QCOMPARE(static_cast<uint8_t>(quickDisk.at(2047)), static_cast<uint8_t>(0xEEU));
    }
}

void TestStateExport::testSaveRawExactBytes()
{
    std::array<uint8_t, 2048> input { };
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<uint8_t>((i * 73U) & 0xFFU);
    }

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("charset.raw"));

    const auto res = StateExport::saveRaw(path, input.data(), input.size());
    QVERIFY(res.isOk());
    QCOMPARE(res.value(), 2048LL);

    const QByteArray disk = ReadWholeFile(path);
    QCOMPARE(disk.size(), static_cast<qsizetype>(input.size()));
    QVERIFY(std::memcmp(disk.constData(), input.data(), input.size()) == 0);
}

void TestStateExport::testSavePrgLittleEndianLoadAddress()
{
    std::array<uint8_t, 256> payload { };
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<uint8_t>(i);
    }

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("chars.prg"));

    const auto res = StateExport::savePRG(path, payload.data(), payload.size(), 0xC801U);
    QVERIFY(res.isOk());
    QCOMPARE(res.value(), 258LL);

    const QByteArray disk = ReadWholeFile(path);
    QCOMPARE(disk.size(), static_cast<qsizetype>(258));
    QCOMPARE(static_cast<uint8_t>(disk[0]), static_cast<uint8_t>(0x01U));
    QCOMPARE(static_cast<uint8_t>(disk[1]), static_cast<uint8_t>(0xC8U));
    QVERIFY(std::memcmp(disk.constData() + 2, payload.data(), payload.size()) == 0);

    State loaded;
    quint16 outAddr = 0;
    const auto loadRes = StateImport::loadPRG(loaded, path, &outAddr);
    QVERIFY(loadRes.isOk());
    QCOMPARE(outAddr, static_cast<quint16>(0xC801U));
    QVERIFY(std::memcmp(loaded.charset().data(), payload.data(), payload.size()) == 0);
}

void TestStateExport::testSaveAsmFormatAndCoreAppVersion()
{
    const QString previousVersion = QCoreApplication::applicationVersion();
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));

    std::array<uint8_t, 17> buf { };
    for (size_t i = 0; i < 16U; ++i) {
        buf[i] = static_cast<uint8_t>(i);
    }
    buf[16] = 0xFEU;

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("hero.s"));

    const auto res = StateExport::saveAsm(path, buf.data(), buf.size(), QStringLiteral("hero_chars"));
    QVERIFY(res.isOk());

    const QString text = QString::fromUtf8(ReadWholeFile(path));
    QVERIFY(text.contains(QStringLiteral("; Exported using VChar64 v1.0.0")));
    QVERIFY(text.contains(QStringLiteral("hero_chars\n")));
    QVERIFY(text.contains(QStringLiteral(".byte $00,$01,$02,$03,$04,$05,$06,$07,$08,$09,$0a,$0b,$0c,$0d,$0e,$0f")));
    QVERIFY(text.contains(QStringLiteral(".byte $fe\t; 16")));
    QVERIFY(text.contains(QStringLiteral("HERO_CHARS_COUNT = 17")));

    QCoreApplication::setApplicationVersion(previousVersion);
}

void TestStateExport::testSaveAsmLabelSanitization()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const std::array<uint8_t, 4> bytes = { 0x11U, 0x22U, 0x33U, 0x44U };
    const std::array<uint16_t, 2> words = { 0x0102U, 0x0304U };

    // 1. saveAsm sanitizes leading digits, punctuation, and injected newlines.
    const QString asmPath = tempDir.filePath(QStringLiteral("sanitized.s"));
    QVERIFY(StateExport::saveAsm(asmPath, bytes.data(), bytes.size(), QStringLiteral("64.level-1")).isOk());
    const QString asmText = QString::fromUtf8(ReadWholeFile(asmPath));
    QVERIFY(asmText.contains(QStringLiteral("_64_level_1\n")));
    QVERIFY(asmText.contains(QStringLiteral("_64_LEVEL_1_COUNT = 4\n")));

    // 2. Empty label falls back to vchar64_data, and newline injection cannot break out of label line.
    const QString injectedPath = tempDir.filePath(QStringLiteral("injected.s"));
    QVERIFY(StateExport::saveAsm16(
        injectedPath,
        words.data(),
        words.size(),
        QStringLiteral("tiles\n.org $1000"))
            .isOk());
    const QString injectedText = QString::fromUtf8(ReadWholeFile(injectedPath));
    QVERIFY(injectedText.contains(QStringLiteral("tiles__org__1000\n")));
    QVERIFY(!injectedText.contains(QStringLiteral("\n.org $1000")));

    // 3. saveTilesAsm also sanitizes the label while preserving per-tile name comments.
    const QString tilesAsmPath = tempDir.filePath(QStringLiteral("named_tiles.s"));
    QVERIFY(StateExport::saveTilesAsm(
        tilesAsmPath,
        bytes.data(),
        bytes.size(),
        2U,
        { QStringLiteral("Hero"), QString() },
        QStringLiteral("99-tiles"))
            .isOk());
    const QString tilesAsmText = QString::fromUtf8(ReadWholeFile(tilesAsmPath));
    QVERIFY(tilesAsmText.contains(QStringLiteral("_99_tiles\n")));
    QVERIFY(tilesAsmText.contains(QStringLiteral("_99_TILES_COUNT = 4\n")));
    QVERIFY(tilesAsmText.contains(QStringLiteral("; Tile 0: Hero\n")));
}

void TestStateExport::testSaveCEmptyBufferRejected()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString path = tempDir.filePath(QStringLiteral("should_not_exist.c"));
    const auto fileRes = StateExport::saveC(path, nullptr, 0U, QStringLiteral("empty"));
    QVERIFY(!fileRes.isOk());
    QCOMPARE(fileRes.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!QFileInfo::exists(path));
}

void TestStateExport::testSaveCBoundarySizesAndIdentifierSanitization()
{
    QCOMPARE(StateExport::sanitizeCIdentifier(QStringLiteral("64.level-1")), QStringLiteral("_64_level_1"));
    QCOMPARE(StateExport::sanitizeCIdentifier(QString { }), QStringLiteral("vchar64_data"));
    QCOMPARE(StateExport::sanitizeCIdentifier(QStringLiteral("charset$main")), QStringLiteral("charset_main"));

    const std::array<size_t, 5> kSizes = { 1U, 16U, 17U, 33U, 2048U };
    const std::array<std::pair<QString, QString>, 3> kLabels = { {
        { QStringLiteral("64.level-1"), QStringLiteral("_64_level_1") },
        { QString { }, QStringLiteral("vchar64_data") },
        { QStringLiteral("charset$main"), QStringLiteral("charset_main") },
    } };

    const QString cCompiler = FindC17Compiler();
    const QRegularExpression kHexTokenRe(QStringLiteral("^0x([0-9a-f]{2})$"));

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QStringList generatedCPaths;

    int caseCounter = 0;
    for (const size_t n : kSizes) {
        std::vector<uint8_t> data(n, 0U);
        for (size_t i = 0; i < n; ++i) {
            // Exercise high bytes 0x80..0xFF to catch signed char narrowing bugs.
            data[i] = static_cast<uint8_t>(0x80U | ((i * 37U + 5U) & 0x7FU));
        }

        for (const auto& [rawLabel, expectedId] : kLabels) {
            const QString filePath = tempDir.filePath(
                QStringLiteral("export_%1_%2.c").arg(n).arg(caseCounter++));

            const auto res = StateExport::saveC(filePath, data.data(), data.size(), rawLabel);
            QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));

            const QString cText = QString::fromUtf8(ReadWholeFile(filePath));
            QVERIFY(cText.contains(QStringLiteral("#include <stdint.h>\n")));
            QVERIFY(!cText.contains(QStringLiteral("const char")));
            QVERIFY(!cText.contains(QStringLiteral("[][16]")));

            const QString expectedDefine = QStringLiteral("#define %1_COUNT %2\n")
                                               .arg(expectedId.toUpper())
                                               .arg(n);
            const QString expectedDecl = QStringLiteral("const uint8_t %1[%2] = {")
                                             .arg(expectedId)
                                             .arg(n);
            QVERIFY2(cText.contains(expectedDefine), qPrintable(cText));
            QVERIFY2(cText.contains(expectedDecl), qPrintable(cText));

            // Unconditional in-process C initializer grammar & comma-boundary verification.
            const qsizetype openBrace = cText.indexOf(QLatin1Char('{'));
            const qsizetype closeBrace = cText.lastIndexOf(QStringLiteral("};"));
            QVERIFY(openBrace > 0 && closeBrace > openBrace);

            const QString initializerBody = cText.mid(openBrace + 1, closeBrace - openBrace - 1).trimmed();
            QVERIFY(!initializerBody.endsWith(QLatin1Char(',')));

            const QStringList rawTokens = initializerBody.split(QLatin1Char(','));
            QCOMPARE(rawTokens.size(), static_cast<qsizetype>(n));

            for (size_t i = 0; i < n; ++i) {
                const QString tok = rawTokens.at(static_cast<qsizetype>(i)).trimmed();
                const QRegularExpressionMatch match = kHexTokenRe.match(tok);
                QVERIFY2(
                    match.hasMatch(),
                    qPrintable(QStringLiteral("Malformed C hex token '%1' at index %2 (N=%3)")
                            .arg(tok)
                            .arg(i)
                            .arg(n)));
                bool ok = false;
                const uint parsed = match.captured(1).toUInt(&ok, 16);
                QVERIFY(ok);
                QCOMPARE(static_cast<uint8_t>(parsed), data[i]);
            }

            generatedCPaths.append(filePath);
        }
    }

    // Batch strict ISO C17 syntax verification across all generated files in one invocation.
    VerifyC17SyntaxWithHostCompiler(cCompiler, generatedCPaths);
}

void TestStateExport::testQuickExportDispatchesExportFormatC()
{
    State state;
    state.resetCharsetBuffer();

    State::ExportProperties props { };
    props.addresses[0] = 0x2000U;
    props.addresses[1] = 0x2800U;
    props.addresses[2] = 0xD800U;
    props.format = State::EXPORT_FORMAT_C;
    props.features = State::EXPORT_FEATURE_ALL;

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString baseFile = tempDir.filePath(QStringLiteral("game.c"));

    QVERIFY(state.exportC(baseFile, props).isOk());

    // Mutate charset byte 0 from 0x00 -> 0x7E and invoke quick-export State::export_() (Ctrl+E path).
    State::CharsetBuffer mutated = state.charset();
    mutated[0] = 0x7EU;
    state.setCharsetBytes(mutated.data(), mutated.size());

    const auto quickRes = state.export_();
    QVERIFY2(quickRes.isOk(), qPrintable(quickRes.isOk() ? QString() : quickRes.error().detail));

    const std::array<QString, 3> kGenerated = {
        tempDir.filePath(QStringLiteral("game-charset.c")),
        tempDir.filePath(QStringLiteral("game-map.c")),
        tempDir.filePath(QStringLiteral("game-colors.c")),
    };

    for (const QString& cFile : kGenerated) {
        QVERIFY2(QFileInfo::exists(cFile), qPrintable(cFile));
        const QString content = QString::fromUtf8(ReadWholeFile(cFile));
        QVERIFY(content.contains(QStringLiteral("#include <stdint.h>")));
        QVERIFY(content.contains(QStringLiteral("const uint8_t ")));
        QVERIFY(!content.contains(QStringLiteral(".byte $")));
    }

    const QString charsetC = QString::fromUtf8(ReadWholeFile(kGenerated[0]));
    QVERIFY(charsetC.contains(QStringLiteral("0x7e")));
}

void TestStateExport::testFilenameFixSuffixMultiDotPreservation()
{
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level1.v2.raw"), State::EXPORT_FEATURE_CHARSET),
        QStringLiteral("/tmp/dir.v1/level1.v2-charset.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level1.v2.raw"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("/tmp/dir.v1/level1.v2-map.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level1.v2.raw"), State::EXPORT_FEATURE_COLORS),
        QStringLiteral("/tmp/dir.v1/level1.v2-colors.raw"));

    // Idempotent suffix replacement when input already ends with -charset / -map / -colors.
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level1.v2-charset.c"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("/tmp/dir.v1/level1.v2-map.c"));
}

void TestStateExport::testMapFilenameFixSuffixDottedDirsAndDigitStems()
{
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 0, 1),
        QStringLiteral("level-map.bin"));

    // Multi-map 2-digit minimum zero-padding (mapCount = 120)
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 0, 120),
        QStringLiteral("level-map01.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 8, 120),
        QStringLiteral("level-map09.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 9, 120),
        QStringLiteral("level-map10.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 98, 120),
        QStringLiteral("level-map99.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 99, 120),
        QStringLiteral("level-map100.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level.bin"), 119, 120),
        QStringLiteral("level-map120.bin"));

    // Multi-dot filenames & extensionless files inside dotted directories
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/game.v2.bin"), 1, 3),
        QStringLiteral("/tmp/dir.v1/game.v2-map02.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/level"), 0, 3),
        QStringLiteral("/tmp/dir.v1/level-map01"));

    // Root '/' path handling
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/level.bin"), 0, 2),
        QStringLiteral("/level-map01.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/level"), 1, 2),
        QStringLiteral("/level-map02"));

    // Non-map trailing digits in user stem MUST NOT be stripped
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("level01.raw"), 0, 2),
        QStringLiteral("level01-map01.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level01.raw"), State::EXPORT_FEATURE_CHARSET),
        QStringLiteral("level01-charset.raw"));

    // Existing -map01 / -map100 suffix stripping & replacement
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v1-map01.raw"), State::EXPORT_FEATURE_CHARSET),
        QStringLiteral("/tmp/dir.v1/level.v1-charset.raw"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/dir.v1/level.v1-map01.raw"), 2, 4),
        QStringLiteral("/tmp/dir.v1/level.v1-map03.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/dir.v1/level-map100"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("/tmp/dir.v1/level-map"));
}

void TestStateExport::testMultiMapExportsRawPrgAsmCAndCurrentMapOnlyFlag()
{
    State state;
    std::vector<State::MapBuffer> maps = {
        { 0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U },
        { 0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U },
        { 0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U },
    };
    QVERIFY(state.replaceMaps(QSize(3, 2), maps));
    state.setMapIndex(1);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const auto expectedBytes = [](const State::MapBuffer& buf) {
        QByteArray out;
        out.reserve(static_cast<qsizetype>(buf.size()));
        for (const uint16_t cell : buf) {
            out.append(static_cast<char>(cell & 0xFFU));
        }
        return out;
    };

    // 1. "All maps" mode (EXPORT_FEATURE_ALL, bit 4 clear)
    {
        State::ExportProperties props { };
        props.addresses[0] = 0x3800U;
        props.addresses[1] = 0x4400U;
        props.addresses[2] = 0xD800U;
        props.features = State::EXPORT_FEATURE_ALL;

        // RAW
        props.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("game.raw")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("game-charset.raw"))));
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("game-colors.raw"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-map.raw"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = tempDir.filePath(QStringLiteral("game-map0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(path));
            QCOMPARE(ReadWholeFile(path), expectedBytes(state.mapAt(i)));
        }

        // PRG
        props.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(tempDir.filePath(QStringLiteral("game.prg")), props).isOk());
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-map.prg"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = tempDir.filePath(QStringLiteral("game-map0%1.prg").arg(i + 1));
            const QByteArray raw = ReadWholeFile(path);
            QCOMPARE(raw.size(), static_cast<qsizetype>(8));
            QCOMPARE(static_cast<uint8_t>(raw.at(0)), static_cast<uint8_t>(0x00U));
            QCOMPARE(static_cast<uint8_t>(raw.at(1)), static_cast<uint8_t>(0x44U));
            QCOMPARE(raw.mid(2), expectedBytes(state.mapAt(i)));
        }

        // ASM
        props.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(tempDir.filePath(QStringLiteral("game.s")), props).isOk());
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-map.s"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = tempDir.filePath(QStringLiteral("game-map0%1.s").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(path));
            QVERIFY(text.contains(QStringLiteral("map0%1\n").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("MAP0%1_COUNT = 6").arg(i + 1)));
        }

        // C (including strict C17 syntax verification when host compiler is present)
        props.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(tempDir.filePath(QStringLiteral("game.c")), props).isOk());
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("game-map.c"))));
        const QString compiler = FindC17Compiler();
        QStringList mapCPaths;
        for (int i = 0; i < 3; ++i) {
            const QString path = tempDir.filePath(QStringLiteral("game-map0%1.c").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(path));
            QVERIFY(text.contains(QStringLiteral("const uint8_t map0%1[6]").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("#define MAP0%1_COUNT 6").arg(i + 1)));
            mapCPaths.append(path);
        }
        VerifyC17SyntaxWithHostCompiler(compiler, mapCPaths);
    }

    // 2. "Current map only" mode (EXPORT_FEATURE_MAP | EXPORT_FEATURE_CURRENT_MAP_ONLY, active mapIndex = 1)
    {
        State::ExportProperties props { };
        props.addresses[1] = 0x4400U;
        props.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;

        // RAW
        props.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("cur.raw")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map.raw"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map01.raw"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-map.raw"))), expectedBytes(state.mapAt(1)));

        // PRG
        props.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(tempDir.filePath(QStringLiteral("cur.prg")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map.prg"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map01.prg"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-map.prg"))).mid(2), expectedBytes(state.mapAt(1)));

        // ASM
        props.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(tempDir.filePath(QStringLiteral("cur.s")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map.s"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map01.s"))));
        const QString asmText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-map.s"))));
        QVERIFY(asmText.contains(QStringLiteral("map\n")));
        QVERIFY(asmText.contains(QStringLiteral("MAP_COUNT = 6")));

        // C
        props.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(tempDir.filePath(QStringLiteral("cur.c")), props).isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map.c"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("cur-map01.c"))));
        const QString cText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("cur-map.c"))));
        QVERIFY(cText.contains(QStringLiteral("const uint8_t map[6]")));
        QVERIFY(cText.contains(QStringLiteral("#define MAP_COUNT 6")));
    }

    // 3. Quick Export (State::export_()) persistence
    {
        State::ExportProperties props { };
        props.format = State::EXPORT_FORMAT_RAW;
        props.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;
        state.setExportPropertiesDirect(props);

        const QString quickBase = tempDir.filePath(QStringLiteral("quick.raw"));
        QVERIFY(state.exportRaw(quickBase, props).isOk());
        QVERIFY(QFile::remove(tempDir.filePath(QStringLiteral("quick-map.raw"))));

        state.setMapIndex(2);
        QVERIFY(state.export_().isOk());
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("quick-map.raw"))));
        QVERIFY(!QFileInfo::exists(tempDir.filePath(QStringLiteral("quick-map01.raw"))));
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("quick-map.raw"))), expectedBytes(state.mapAt(2)));

        // Clear EXPORT_FEATURE_CURRENT_MAP_ONLY and verify export_() writes all 3 maps.
        props.features = State::EXPORT_FEATURE_MAP;
        state.setExportPropertiesDirect(props);
        QVERIFY(state.export_().isOk());
        for (int i = 0; i < 3; ++i) {
            const QString path = tempDir.filePath(QStringLiteral("quick-map0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(path));
            QCOMPARE(ReadWholeFile(path), expectedBytes(state.mapAt(i)));
        }
    }
}

void TestStateExport::testQSaveFileFailurePropagationRootSafe()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // Create a regular file "not_a_directory" so "not_a_directory/impossible.out" fails deterministically even as root!
    const QString blockerPath = tempDir.filePath(QStringLiteral("not_a_directory"));
    {
        QFile blocker(blockerPath);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        QCOMPARE(blocker.write("x", 1), 1LL);
    }

    const QString impossibleTarget = blockerPath + QStringLiteral("/impossible.out");
    const std::array<uint8_t, 16> sample = { 1U, 2U, 3U, 4U };
    QImage validImg(8, 8, QImage::Format_ARGB32);
    validImg.fill(0xFFFFFFFFU);

    State dirtyState;
    dirtyState.tileInvert(0); // Make dirtyState.isModified() == true
    QVERIFY(dirtyState.isModified());

    const auto rVchar = StateExport::saveVChar64(dirtyState, impossibleTarget);
    QVERIFY(!rVchar.isOk());
    QCOMPARE(rVchar.error().code, vchar64::ErrorCode::FileOpenFailed);

    const auto rRaw = StateExport::saveRaw(impossibleTarget, sample.data(), sample.size());
    QVERIFY(!rRaw.isOk());
    QCOMPARE(rRaw.error().code, vchar64::ErrorCode::FileOpenFailed);

    const auto rPrg = StateExport::savePRG(impossibleTarget, sample.data(), sample.size(), 0x2000U);
    QVERIFY(!rPrg.isOk());
    QCOMPARE(rPrg.error().code, vchar64::ErrorCode::FileOpenFailed);

    const auto rAsm = StateExport::saveAsm(impossibleTarget, sample.data(), sample.size(), QStringLiteral("lbl"));
    QVERIFY(!rAsm.isOk());
    QCOMPARE(rAsm.error().code, vchar64::ErrorCode::FileOpenFailed);

    const auto rC = StateExport::saveC(impossibleTarget, sample.data(), sample.size(), QStringLiteral("lbl"));
    QVERIFY(!rC.isOk());
    QCOMPARE(rC.error().code, vchar64::ErrorCode::FileOpenFailed);

    const auto rPng = StateExport::savePNG(impossibleTarget, validImg);
    QVERIFY(!rPng.isOk());
    QCOMPARE(rPng.error().code, vchar64::ErrorCode::FileOpenFailed);

    State::ExportProperties props { };
    props.features = State::EXPORT_FEATURE_CHARSET;
    props.format = State::EXPORT_FORMAT_RAW;
    QVERIFY(!dirtyState.exportRaw(impossibleTarget, props).isOk());

    // Failed saveProject MUST NOT clear _undoStack->isClean() / isModified()!
    const auto saveProjRes = dirtyState.saveProject(impossibleTarget);
    QVERIFY(!saveProjRes.isOk());
    QVERIFY(dirtyState.isModified());
    QVERIFY(!dirtyState.getUndoStack()->isClean());
}

void TestStateExport::testQSaveFileAtomicityPreservesExistingFileOnAbort()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString existingPath = tempDir.filePath(QStringLiteral("precious_project.vchar64proj"));
    const QByteArray kSentinel("EXISTING_USER_PROJECT_KEEP_SAFE!");
    QCOMPARE(kSentinel.size(), static_cast<qsizetype>(32));

    {
        QFile seed(existingPath);
        QVERIFY(seed.open(QIODevice::WriteOnly));
        QCOMPARE(seed.write(kSentinel), static_cast<qint64>(kSentinel.size()));
    }

    const std::array<uint8_t, 4> buf = { 1U, 2U, 3U, 4U };

    // 1. Pre-open validation failures across StateExport writers must leave existingPath untouched.
    QVERIFY(!StateExport::saveC(existingPath, buf.data(), 0U, QStringLiteral("id")).isOk());
    QCOMPARE(ReadWholeFile(existingPath), kSentinel);

    QVERIFY(!StateExport::savePNG(existingPath, QImage { }).isOk());
    QCOMPARE(ReadWholeFile(existingPath), kSentinel);

    QVERIFY(!StateExport::saveRaw(existingPath, nullptr, 16U).isOk());
    QCOMPARE(ReadWholeFile(existingPath), kSentinel);

    QVERIFY(!StateExport::saveTilesAsm(existingPath, buf.data(), buf.size(), 0U, { }, QStringLiteral("tiles")).isOk());
    QCOMPARE(ReadWholeFile(existingPath), kSentinel);

    const vchar64::FontKerningTable disabledKerning;
    QVERIFY(!StateExport::saveKerningRaw(existingPath, disabledKerning, 1, 1).isOk());
    QCOMPARE(ReadWholeFile(existingPath), kSentinel);

#ifdef Q_OS_UNIX
    // 2. When the target file itself is writable (0644) inside a read-only directory (0555),
    //    naive QFile(WriteOnly|Truncate) would clobber the file whereas atomic QSaveFile fails
    //    creating its sibling temp file and preserves the original contents intact.
    if (::geteuid() != 0) {
        const QString lockedDir = tempDir.filePath(QStringLiteral("readonly_parent"));
        QVERIFY(QDir().mkdir(lockedDir));
        const QString lockedTarget = QDir(lockedDir).filePath(QStringLiteral("existing.vchar64proj"));
        {
            QFile seed(lockedTarget);
            QVERIFY(seed.open(QIODevice::WriteOnly));
            QCOMPARE(seed.write(kSentinel), static_cast<qint64>(kSentinel.size()));
        }

        const QByteArray nativeLockedDir = QFile::encodeName(lockedDir);
        const QByteArray nativeLockedTarget = QFile::encodeName(lockedTarget);
        QCOMPARE(::chmod(nativeLockedTarget.constData(), 0644), 0);
        QCOMPARE(::chmod(nativeLockedDir.constData(), 0555), 0);

        struct RestoreDirPermissions {
            QByteArray dirPath;
            ~RestoreDirPermissions()
            {
                ::chmod(dirPath.constData(), 0755);
            }
        } restoreGuard { nativeLockedDir };

        const State state;
        const auto saveProjRes = StateExport::saveVChar64(state, lockedTarget);
        QVERIFY(!saveProjRes.isOk());
        QCOMPARE(saveProjRes.error().code, vchar64::ErrorCode::FileOpenFailed);
        QCOMPARE(ReadWholeFile(lockedTarget), kSentinel);

        const auto saveRawRes = StateExport::saveRaw(lockedTarget, buf.data(), buf.size());
        QVERIFY(!saveRawRes.isOk());
        QCOMPARE(saveRawRes.error().code, vchar64::ErrorCode::FileOpenFailed);
        QCOMPARE(ReadWholeFile(lockedTarget), kSentinel);
    }
#endif
}

void TestStateExport::testExportFeatureColorsFormulaicVsArbitrary()
{
    // 1. Verify exportTileColorsByteCount() across Formulaic and Arbitrary tile counts.
    {
        State state;
        QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(State::kLegacyTileColorsCount));
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(State::kLegacyTileColorsCount));

        QVERIFY(state.setTilePropertiesDirect({ QSize(5, 5), 1, State::TILE_LAYOUT_ARBITRARY, 194 }));
        QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(194));
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(300));
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1024 }));
        QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(1024));
    }

    // 2. Export EXPORT_FEATURE_COLORS for 300-tile Arbitrary state across RAW, PRG, ASM, and C.
    State arbState;
    QVERIFY(arbState.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
    for (int t = 0; t < 300; ++t) {
        arbState.setTileColorDirect(t, static_cast<uint8_t>((t + 3) & 0x0F));
    }

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString base = tempDir.filePath(QStringLiteral("arb300.bin"));

    State::ExportProperties props { };
    props.features = State::EXPORT_FEATURE_COLORS;
    props.addresses[2] = 0xD800U;

    QVERIFY(arbState.exportRaw(base, props).isOk());
    const QByteArray rawColors = ReadWholeFile(tempDir.filePath(QStringLiteral("arb300-colors.bin")));
    QCOMPARE(rawColors.size(), static_cast<qsizetype>(300));
    QCOMPARE(static_cast<uint8_t>(rawColors.at(299)), static_cast<uint8_t>((299 + 3) & 0x0F));

    QVERIFY(arbState.exportPRG(base, props).isOk());
    const QByteArray prgColors = ReadWholeFile(tempDir.filePath(QStringLiteral("arb300-colors.bin")));
    QCOMPARE(prgColors.size(), static_cast<qsizetype>(302));
    QCOMPARE(static_cast<uint8_t>(prgColors.at(0)), static_cast<uint8_t>(0x00U));
    QCOMPARE(static_cast<uint8_t>(prgColors.at(1)), static_cast<uint8_t>(0xD8U));

    QVERIFY(arbState.exportAsm(base, props).isOk());
    const QString asmText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("arb300-colors.bin"))));
    QVERIFY(asmText.contains(QStringLiteral("COLORS_COUNT = 300\n")));

    const QString cPath = tempDir.filePath(QStringLiteral("arb300_c.c"));
    QVERIFY(arbState.exportC(cPath, props).isOk());
    const QString cText = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("arb300_c-colors.c"))));
    QVERIFY(cText.contains(QStringLiteral("#define COLORS_COUNT 300\n")));
    QVERIFY(cText.contains(QStringLiteral("const uint8_t colors[300] = {")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), tempDir.filePath(QStringLiteral("arb300_c-colors.c")));
}

void TestStateExport::testExportFeatureTilesAndFilenameSuffix()
{
    // 1. Suffix generation & stripping idempotency.
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-tiles.bin"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("level-map.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level.v2-map01.bin"), State::EXPORT_FEATURE_TILES),
        QStringLiteral("level.v2-tiles.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-char-colors.bin"), State::EXPORT_FEATURE_TILES),
        QStringLiteral("level-tiles.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("my-tile.raw"), State::EXPORT_FEATURE_TILES),
        QStringLiteral("my-tile-tiles.raw"));

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 2. Formulaic synthesis (2x2, interleaved=64 -> 64 * 4 = 256 bytes).
    {
        State formulaState;
        QVERIFY(formulaState.setTilePropertiesDirect({ QSize(2, 2), 64 }));
        State::ExportProperties props { };
        props.features = State::EXPORT_FEATURE_TILES;
        const QString path = tempDir.filePath(QStringLiteral("formula.bin"));
        QVERIFY(formulaState.exportRaw(path, props).isOk());
        const QByteArray raw = ReadWholeFile(tempDir.filePath(QStringLiteral("formula-tiles.bin")));
        QCOMPARE(raw.size(), static_cast<qsizetype>(256));
        // Tile 3: chars { 3, 67, 131, 195 }
        QCOMPARE(static_cast<uint8_t>(raw.at(12)), static_cast<uint8_t>(3U));
        QCOMPARE(static_cast<uint8_t>(raw.at(13)), static_cast<uint8_t>(67U));
        QCOMPARE(static_cast<uint8_t>(raw.at(14)), static_cast<uint8_t>(131U));
        QCOMPARE(static_cast<uint8_t>(raw.at(15)), static_cast<uint8_t>(195U));
    }

    // 3. Arbitrary 300 2x2 tiles -> 1,200 bytes across RAW, PRG ($4800), ASM, and C17.
    {
        State arbState;
        QVERIFY(arbState.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        for (int t = 0; t < 300; ++t) {
            arbState.setTileCharIndex(t, 0, 0, (t * 3 + 1) & 0xFF, false);
            arbState.setTileCharIndex(t, 1, 0, (t * 3 + 2) & 0xFF, false);
            arbState.setTileCharIndex(t, 0, 1, (t * 3 + 3) & 0xFF, false);
            arbState.setTileCharIndex(t, 1, 1, (t * 3 + 4) & 0xFF, false);
        }

        State::ExportProperties props { };
        props.features = State::EXPORT_FEATURE_TILES;
        props.addresses[3] = 0x4800U;

        const QString rawBase = tempDir.filePath(QStringLiteral("arb.raw"));
        QVERIFY(arbState.exportRaw(rawBase, props).isOk());
        const QByteArray rawTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("arb-tiles.raw")));
        QCOMPARE(rawTiles.size(), static_cast<qsizetype>(1200));
        QByteArray expectedRawTiles(1200, '\0');
        for (int i = 0; i < 1200; ++i) {
            expectedRawTiles[i] = static_cast<char>(arbState.tileTable()[static_cast<size_t>(i)] & 0xFFU);
        }
        QCOMPARE(rawTiles, expectedRawTiles);

        const QString prgBase = tempDir.filePath(QStringLiteral("arb.prg"));
        QVERIFY(arbState.exportPRG(prgBase, props).isOk());
        const QByteArray prgTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("arb-tiles.prg")));
        QCOMPARE(prgTiles.size(), static_cast<qsizetype>(1202));
        QCOMPARE(static_cast<uint8_t>(prgTiles.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(prgTiles.at(1)), static_cast<uint8_t>(0x48U));

        const QString asmBase = tempDir.filePath(QStringLiteral("arb.s"));
        QVERIFY(arbState.exportAsm(asmBase, props).isOk());
        const QString asmTiles = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("arb-tiles.s"))));
        QVERIFY(asmTiles.contains(QStringLiteral("tiles\n")));
        QVERIFY(asmTiles.contains(QStringLiteral("TILES_COUNT = 1200\n")));

        const QString cBase = tempDir.filePath(QStringLiteral("arb.c"));
        QVERIFY(arbState.exportC(cBase, props).isOk());
        const QString cTilesPath = tempDir.filePath(QStringLiteral("arb-tiles.c"));
        const QString cTiles = QString::fromUtf8(ReadWholeFile(cTilesPath));
        QVERIFY(cTiles.contains(QStringLiteral("#define TILES_COUNT 1200\n")));
        QVERIFY(cTiles.contains(QStringLiteral("const uint8_t tiles[1200] = {")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), cTilesPath);
    }
}

void TestStateExport::testMapExportWidthAuto8BitAnd16BitLe()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. <= 256 tiles with kAuto -> 8-bit map export.
    {
        State state256;
        QVERIFY(state256.replaceMap(QSize(3, 1), State::MapBuffer { 1U, 2U, 255U }));
        State::ExportProperties props { };
        props.features = State::EXPORT_FEATURE_MAP;
        props.mapWidth = State::MapExportWidth::kAuto;

        QVERIFY(state256.exportRaw(tempDir.filePath(QStringLiteral("m256.raw")), props).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("m256-map.raw"))), QByteArray::fromHex("0102ff"));

        QVERIFY(state256.exportAsm(tempDir.filePath(QStringLiteral("m256.s")), props).isOk());
        const QString asm256 = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("m256-map.s"))));
        QVERIFY(asm256.contains(QStringLiteral(".byte ")));
        QVERIFY(!asm256.contains(QStringLiteral(".word ")));

        QVERIFY(state256.exportC(tempDir.filePath(QStringLiteral("m256.c")), props).isOk());
        const QString c256 = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("m256-map.c"))));
        QVERIFY(c256.contains(QStringLiteral("const uint8_t map[3] = {")));
    }

    // 2. > 256 tiles (1,024 tiles) with kAuto -> 16-bit LE map export, plus explicit k16Bit on <= 256 tiles.
    {
        State state1024;
        QVERIFY(state1024.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1024 }));
        QVERIFY(state1024.replaceMap(QSize(3, 1), State::MapBuffer { 0x0001U, 0x012BU, 0x03FFU }));

        State::ExportProperties props { };
        props.features = State::EXPORT_FEATURE_MAP;
        props.addresses[1] = 0x4200U;
        props.mapWidth = State::MapExportWidth::kAuto;

        QVERIFY(state1024.exportRaw(tempDir.filePath(QStringLiteral("m1024.raw")), props).isOk());
        QCOMPARE(
            ReadWholeFile(tempDir.filePath(QStringLiteral("m1024-map.raw"))),
            QByteArray::fromHex("01002b01ff03"));

        QVERIFY(state1024.exportPRG(tempDir.filePath(QStringLiteral("m1024.prg")), props).isOk());
        QCOMPARE(
            ReadWholeFile(tempDir.filePath(QStringLiteral("m1024-map.prg"))),
            QByteArray::fromHex("004201002b01ff03"));

        QVERIFY(state1024.exportAsm(tempDir.filePath(QStringLiteral("m1024.s")), props).isOk());
        const QString asm1024 = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("m1024-map.s"))));
        QVERIFY(asm1024.contains(QStringLiteral(".word $0001,$012b,$03ff")));
        QVERIFY(asm1024.contains(QStringLiteral("MAP_COUNT = 3\n")));

        const QString c1024Path = tempDir.filePath(QStringLiteral("m1024-map.c"));
        QVERIFY(state1024.exportC(tempDir.filePath(QStringLiteral("m1024.c")), props).isOk());
        const QString c1024 = QString::fromUtf8(ReadWholeFile(c1024Path));
        QVERIFY(c1024.contains(QStringLiteral("#define MAP_COUNT 3\n")));
        QVERIFY(c1024.contains(QStringLiteral("const uint16_t map[3] = {")));
        QVERIFY(c1024.contains(QStringLiteral("0x0001, 0x012b, 0x03ff")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c1024Path);

        // Verify 8 words/line wrapping on a 10-cell map.
        QVERIFY(state1024.replaceMap(QSize(10, 1), State::MapBuffer { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U }));
        QVERIFY(state1024.exportAsm(tempDir.filePath(QStringLiteral("wrap10.s")), props).isOk());
        const QString asmWrap = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("wrap10-map.s"))));
        QCOMPARE(asmWrap.count(QStringLiteral(".word ")), 2);

        // Explicit k8Bit override emits 1 byte per cell (& 0xFFU) even on > 256 tiles.
        QVERIFY(state1024.replaceMap(QSize(3, 1), State::MapBuffer { 0x0001U, 0x012BU, 0x03FFU }));
        props.mapWidth = State::MapExportWidth::k8Bit;
        QVERIFY(state1024.exportRaw(tempDir.filePath(QStringLiteral("force8.raw")), props).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("force8-map.raw"))), QByteArray::fromHex("012bff"));

        // Explicit k16Bit override emits 16-bit LE even on <= 256 tiles.
        State stateSmall;
        QVERIFY(stateSmall.replaceMap(QSize(2, 1), State::MapBuffer { 5U, 10U }));
        props.mapWidth = State::MapExportWidth::k16Bit;
        QVERIFY(stateSmall.exportRaw(tempDir.filePath(QStringLiteral("force16.raw")), props).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("force16-map.raw"))), QByteArray::fromHex("05000a00"));
    }
}

void TestStateExport::testDocumentImageRenderer300TileArbitrary2x2()
{
    const int savedPalette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);

    // Fill glyphs 0..15 with solid 0xFF foreground pixels so tile sub-cell color is deterministic.
    std::array<uint8_t, 2048> charset { };
    std::fill_n(charset.data(), 16U * 8U, uint8_t { 0xFFU });
    state.setCharsetBytes(charset.data(), charset.size());

    for (int t = 0; t < 300; ++t) {
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                state.setTileCharIndex(t, x, y, (t + x + y) % 16, false);
            }
        }
        state.setTileColorDirect(t, static_cast<uint8_t>(t % 16));
    }
    state.setTileCharIndex(299, 0, 0, 5, false);
    state.setTileColorDirect(299, 7U); // Pepto Yellow

    QVERIFY(state.replaceMap(QSize(2, 1), State::MapBuffer { 0U, 299U }));

    const QImage tilesetImg = DocumentImageRenderer::renderTileset(state, false);
    // tile_columns = 32 / 2 = 16; tile_rows = ceil(300 / 16) = 19 -> 256 x 304 px.
    QCOMPARE(tilesetImg.size(), QSize(256, 304));
    // Tile 299 is at col = 299 % 16 = 11, row = 299 / 16 = 18 -> pixel (176, 288).
    QCOMPARE(tilesetImg.pixelColor(11 * 16, 18 * 16), Palette::getColor(7));

    const QImage mapImg = DocumentImageRenderer::renderMap(state, false);
    QCOMPARE(mapImg.size(), QSize(32, 16));
    QCOMPARE(mapImg.pixelColor(16, 0), Palette::getColor(7));

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString pngBase = tempDir.filePath(QStringLiteral("arb300.png"));
    QVERIFY(state.exportPNG(pngBase, true, true, false, false).isOk());
    const QImage reloadedTileset(tempDir.filePath(QStringLiteral("arb300-charset.png")));
    const QImage reloadedMap(tempDir.filePath(QStringLiteral("arb300-map.png")));
    QCOMPARE(reloadedTileset.size(), QSize(256, 304));
    QCOMPARE(reloadedMap.size(), QSize(32, 16));
    QCOMPARE(reloadedTileset.pixelColor(11 * 16, 18 * 16), Palette::getColor(7));
    QCOMPARE(reloadedMap.pixelColor(16, 0), Palette::getColor(7));

    Palette::setActivePalette(savedPalette);
}

void TestStateExport::testSaveVChar64V6BitmapRoundTripAndV5BackwardsCompat()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. Standard Text/ECM project still emits v5 with zeroed reserved bytes.
    {
        State textState;
        textState.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        const QString v5Path = tempDir.filePath(QStringLiteral("compat_v5.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(textState, v5Path);
        QVERIFY(saveRes.isOk());
        const QByteArray raw = ReadWholeFile(v5Path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)));
        StateImport::VChar64Header hdr { };
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&hdr, raw.constData(), sizeof(hdr));
        std::memcpy(&ext, raw.constData() + sizeof(hdr), sizeof(ext));
        QCOMPARE(hdr.version, uint8_t { 5U });
        for (const uint8_t b : ext.reserved) {
            QCOMPARE(b, uint8_t { 0U });
        }
    }

    // 2. Bitmap_HR Formulaic 1,000-char round-trip (v6, 16-bit map cells, Screen RAM colors).
    {
        State src;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1000);
        charset[999U * 8U + 7U] = 0x5AU;
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(1000);
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(1000);
        tileScreenColors[999] = 0xE3U;
        State::MapBuffer map(40U * 25U, uint16_t { 0U });
        map[999] = 999U;
        State::ScreenColorMapBuffer screenMap(40U * 25U, uint8_t { 0x10U });
        screenMap[999] = 0xA6U;

        QVERIFY(src.assignImportedBuffers(
            charset,
            tileColors,
            QSize(40, 25),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            tileScreenColors,
            { screenMap }));
        src.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        State::ExportProperties ep = src.exportProperties();
        ep.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_SCREEN_COLORS);
        ep.addresses[4] = 0x5200U;
        src.setExportPropertiesDirect(ep);

        const QString v6Path = tempDir.filePath(QStringLiteral("bitmap_hr_v6.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(src, v6Path);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));
        const QByteArray raw = ReadWholeFile(v6Path);
        QCOMPARE(static_cast<qint64>(raw.size()), saveRes.value());
        QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 6U });

        State dst;
        const auto loadRes = StateImport::loadVChar64(dst, v6Path);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(loadRes.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(dst.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(dst.activeCharCount(), 1000);
        QCOMPARE(dst.charset()[999U * 8U + 7U], uint8_t { 0x5AU });
        QCOMPARE(dst.getTileIndexFromMap(QPoint(39, 24)), 999);
        QCOMPARE(dst.getScreenColorForTile(999), uint8_t { 0xE3U });
        QCOMPARE(dst.getScreenColorFromMap(0, QPoint(39, 24)), 0xA6);
        QCOMPARE(dst.exportProperties().addresses[4], uint16_t { 0x5200U });
        QCOMPARE(dst.exportProperties().features, ep.features);
    }

    // 3. Bitmap_MC Arbitrary 1,200 tiles, 16-bit _tileTable, multi-map round-trip.
    {
        State src;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1200);
        charset[1199U * 8U] = 0xE4U;
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(1200);
        tileColors[1199] = 15U;
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(1200);
        tileScreenColors[1199] = 0x8CU;
        std::vector<uint16_t> tileTable(1200U, uint16_t { 0U });
        for (size_t i = 0U; i < 1200U; ++i) {
            tileTable[i] = static_cast<uint16_t>(1199U - i);
        }
        State::MapBuffer map0 = { 0U, 1199U };
        State::MapBuffer map1 = { 1199U, 500U };
        State::ColorMapBuffer cm0 = { 14U, 15U };
        State::ColorMapBuffer cm1 = { 9U, 10U };
        State::ScreenColorMapBuffer scm0 = { 0x12U, 0x34U };
        State::ScreenColorMapBuffer scm1 = { 0x56U, 0x78U };

        QVERIFY(src.assignImportedBuffers(
            charset,
            tileColors,
            QSize(2, 1),
            { map0, map1 },
            { cm0, cm1 },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1200 },
            tileTable,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            tileScreenColors,
            { scm0, scm1 }));

        const QString v6Path = tempDir.filePath(QStringLiteral("bitmap_mc_v6.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(src, v6Path);
        QVERIFY(saveRes.isOk());

        State dst;
        const auto loadRes = StateImport::loadVChar64(dst, v6Path);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(dst.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(dst.maxTiles(), 1200);
        QCOMPARE(dst.getTileCharIndex(0, 0, 0), 1199);
        QCOMPARE(dst.getTileCharIndex(1199, 0, 0), 0);
        QCOMPARE(dst.tileColors()[1199], uint8_t { 15U });
        QCOMPARE(dst.getScreenColorForTile(1199), uint8_t { 0x8CU });
        QCOMPARE(dst.getMapCount(), 2);
        QCOMPARE(dst.getScreenColorFromMap(1, QPoint(1, 0)), 0x78);
    }
}

void TestStateExport::testBitmapExportsCharset16BitTilesAndScreenColorsRawPrgAsmC()
{
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/pic-screen-colors01.bin"), State::EXPORT_FEATURE_CHARSET),
        QStringLiteral("/tmp/pic-charset.bin"));
    QCOMPARE(
        State::mapFilenameFixSuffix(QStringLiteral("/tmp/pic.bin"), 1, 2, State::EXPORT_FEATURE_SCREEN_COLORS),
        QStringLiteral("/tmp/pic-screen-colors02.bin"));

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(300);
    charset[299U * 8U] = 0xAAU;
    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(300);
    State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(300);
    tileScreenColors[0] = 0x21U;
    tileScreenColors[1] = 0x43U;
    std::vector<uint16_t> tileTable = { 299U, 256U };
    State::MapBuffer map0 = { 0U, 1U };
    State::MapBuffer map1 = { 1U, 0U };
    State::ScreenColorMapBuffer scm0 = { 0x65U, 0x87U };
    State::ScreenColorMapBuffer scm1 = { 0xA9U, 0xCBU };

    QVERIFY(state.assignImportedBuffers(
        charset,
        tileColors,
        QSize(2, 1),
        { map0, map1 },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
        tileTable,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        tileScreenColors,
        { scm0, scm1 }));
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(300U * 8U));

    // PER_TILE: single -screen-colors (2 bytes), 16-bit -tiles (2 words = 4 bytes), 2,400-byte -charset.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    State::ExportProperties ep = state.exportProperties();
    ep.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_SCREEN_COLORS);
    ep.addresses[0] = 0x2000U;
    ep.addresses[3] = 0x4800U;
    ep.addresses[4] = 0x4C00U;

    const QString rawBase = tempDir.filePath(QStringLiteral("bm.bin"));
    QVERIFY(state.exportRaw(rawBase, ep).isOk());
    QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("bm-charset.bin"))).size(), 2400);
    const QByteArray rawTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("bm-tiles.bin")));
    QCOMPARE(rawTiles.size(), 4);
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(rawTiles.constData())), quint16 { 299U });
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(rawTiles.constData() + 2)), quint16 { 256U });
    const QByteArray rawScr = ReadWholeFile(tempDir.filePath(QStringLiteral("bm-screen-colors.bin")));
    QCOMPARE(rawScr, QByteArray("\x21\x43", 2));

    // PER_CHAR multi-map: PRG / ASM / C emit -screen-colors01..02 with load address $4C00.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    const QString prgBase = tempDir.filePath(QStringLiteral("bm.prg"));
    QVERIFY(state.exportPRG(prgBase, ep).isOk());
    const QByteArray prgScr2 = ReadWholeFile(tempDir.filePath(QStringLiteral("bm-screen-colors02.prg")));
    QCOMPARE(prgScr2.size(), 4);
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prgScr2.constData())), quint16 { 0x4C00U });
    QCOMPARE(static_cast<uint8_t>(prgScr2[2]), uint8_t { 0xA9U });
    QCOMPARE(static_cast<uint8_t>(prgScr2[3]), uint8_t { 0xCBU });

    const QString asmBase = tempDir.filePath(QStringLiteral("bm.s"));
    QVERIFY(state.exportAsm(asmBase, ep).isOk());
    const QString asmTiles = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("bm-tiles.s"))));
    QVERIFY(asmTiles.contains(QStringLiteral(".word $012b,$0100")));
    const QString asmScr1 = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("bm-screen-colors01.s"))));
    QVERIFY(asmScr1.contains(QStringLiteral("screen_colors01\n")));
    QVERIFY(asmScr1.contains(QStringLiteral(".byte $65,$87")));

    const QString cBase = tempDir.filePath(QStringLiteral("bm.c"));
    QVERIFY(state.exportC(cBase, ep).isOk());
    const QString cTiles = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("bm-tiles.c"))));
    QVERIFY(cTiles.contains(QStringLiteral("const uint16_t tiles[2]")));
    QVERIFY(cTiles.contains(QStringLiteral("0x012b")));
    const QString cScr2 = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("bm-screen-colors02.c"))));
    QVERIFY(cScr2.contains(QStringLiteral("const uint8_t screen_colors02[2]")));
    QVERIFY(cScr2.contains(QStringLiteral("0xa9, 0xcb")));

    // PNG export in Bitmap mode.
    const QString pngBase = tempDir.filePath(QStringLiteral("bm.png"));
    QVERIFY(state.exportPNG(pngBase, true, true, false, true).isOk());
    QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("bm-charset.png"))));
    QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("bm-map01.png"))));
    QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("bm-map02.png"))));
}

void TestStateExport::testSaveVChar64V6MapNamesChunkRoundTripAndUnknownChunkSkip()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // Unnamed multi-map project stays v5 with zero metadata chunk overhead.
    State unnamed;
    unnamed.mapAdd();
    const QString v5Path = tempDir.filePath(QStringLiteral("unnamed.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(unnamed, v5Path).isOk());
    const QByteArray v5Bytes = ReadWholeFile(v5Path);
    QCOMPARE(static_cast<uint8_t>(v5Bytes[5]), uint8_t { 5U });

    // Named multi-map project emits v6 with kV6FlagHasMetadataChunks and MNAM chunk.
    State named;
    named.mapAdd();
    named.mapAdd();
    named.mapRename(0, QStringLiteral("Overworld"));
    named.mapRename(2, QStringLiteral("Cavern — B2"));
    const QString v6Path = tempDir.filePath(QStringLiteral("named.vchar64proj"));
    const auto saveRes = StateExport::saveVChar64(named, v6Path);
    QVERIFY(saveRes.isOk());
    const QByteArray v6Bytes = ReadWholeFile(v6Path);
    QCOMPARE(static_cast<qint64>(v6Bytes.size()), saveRes.value());
    QCOMPARE(static_cast<uint8_t>(v6Bytes[5]), uint8_t { 6U });
    QCOMPARE(
        static_cast<uint8_t>(v6Bytes[sizeof(StateImport::VChar64Header) + 13])
            & StateImport::kV6FlagHasMetadataChunks,
        StateImport::kV6FlagHasMetadataChunks);

    // Reload and verify UTF-8 names + empty middle map round-trip accurately.
    State reloaded;
    const auto loadRes = StateImport::loadVChar64(reloaded, v6Path);
    QVERIFY(loadRes.isOk());
    QCOMPARE(loadRes.value().bytesRead, static_cast<qint64>(v6Bytes.size()));
    QCOMPARE(reloaded.getMapCount(), 3);
    QCOMPARE(reloaded.getMapName(0), QStringLiteral("Overworld"));
    QCOMPARE(reloaded.getMapName(1), QString());
    QCOMPARE(reloaded.getMapName(2), QStringLiteral("Cavern — B2"));

    // Forward-compatibility: appending an unrecognized FourCC chunk loads cleanly with a warning.
    QByteArray withUnknownChunk = v6Bytes;
    withUnknownChunk.append("TEST", 4);
    withUnknownChunk.append("\x04\x00\x00\x00", 4);
    withUnknownChunk.append("ABCD", 4);
    QBuffer unknownBuf(&withUnknownChunk);
    QVERIFY(unknownBuf.open(QIODevice::ReadOnly));
    State loadedUnknown;
    const auto unknownRes = StateImport::loadVChar64(loadedUnknown, unknownBuf);
    QVERIFY(unknownRes.isOk());
    QVERIFY(!unknownRes.value().warnings.isEmpty());
    QCOMPARE(loadedUnknown.getMapName(0), QStringLiteral("Overworld"));
    QCOMPARE(loadedUnknown.getMapName(2), QStringLiteral("Cavern — B2"));

    // Truncated trailing chunk is rejected with FileReadFailed.
    QByteArray truncated = v6Bytes.left(v6Bytes.size() - 3);
    QBuffer truncBuf(&truncated);
    QVERIFY(truncBuf.open(QIODevice::ReadOnly));
    State loadedTrunc;
    const auto truncRes = StateImport::loadVChar64(loadedTrunc, truncBuf);
    QVERIFY(!truncRes.isOk());
    QCOMPARE(truncRes.error().code, vchar64::ErrorCode::FileReadFailed);
}

void TestStateExport::test32x32ArbitraryV6SaveAndTilesExportRawAsmC()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. 32x32 Arbitrary Bitmap Hi-Res (4 tiles, 1,024 chars -> 4,096 16-bit tile entries).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1024);
        for (size_t i = 0U; i < charset.size(); ++i) {
            charset[i] = static_cast<uint8_t>((i * 19U + 7U) & 0xFFU);
        }
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(4);
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(4);
        tileScreenColors = { 0x10U, 0x21U, 0x32U, 0x43U };

        constexpr size_t kArea = 32U * 32U;
        std::vector<uint16_t> tileTable(4U * kArea, uint16_t { 0U });
        // Distinct corner values across tile 0 including indices >= 256.
        tileTable[0U] = 0x0101U; // (0, 0)
        tileTable[31U] = 0x0222U; // (31, 0)
        tileTable[31U * 32U] = 0x0333U; // (0, 31)
        tileTable[31U * 32U + 31U] = 0x03FFU; // (31, 31)
        tileTable[3U * kArea + 31U * 32U + 31U] = 0x03FEU; // last entry of tile 3

        QVERIFY(state.assignImportedBuffers(
            charset,
            tileColors,
            QSize(4, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            tileTable,
            State::CHARACTER_MODE_BITMAP_HIRES,
            tileScreenColors,
            { State::ScreenColorMapBuffer { 0x10U, 0x21U, 0x32U, 0x43U } }));

        State::ExportProperties ep = state.exportProperties();
        ep.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_SCREEN_COLORS);
        ep.addresses[3] = 0x4800U;
        state.setExportPropertiesDirect(ep);

        // (1) v6 save + reload round-trip.
        const QString projPath = tempDir.filePath(QStringLiteral("huge32.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(state, projPath);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));
        const QByteArray projBytes = ReadWholeFile(projPath);
        QCOMPARE(static_cast<uint8_t>(projBytes[5]), uint8_t { 6U });

        State reloaded;
        const auto loadRes = StateImport::loadVChar64(reloaded, projPath);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(reloaded.tileProperties(), state.tileProperties());
        QCOMPARE(reloaded.tileTable(), state.tileTable());
        QCOMPARE(reloaded.charset(), state.charset());

        // (2) RAW export: 4,096 16-bit LE words = 8,192 bytes.
        QVERIFY(state.exportRaw(tempDir.filePath(QStringLiteral("huge.bin")), ep).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("huge-charset.bin"))).size(), 8192);
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("huge-map.bin"))).size(), 4);
        QVERIFY(QFileInfo::exists(tempDir.filePath(QStringLiteral("huge-screen-colors.bin"))));

        const QByteArray rawTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("huge-tiles.bin")));
        QCOMPARE(rawTiles.size(), 8192);
        auto readWordAt = [&rawTiles](size_t index) {
            return qFromLittleEndian<quint16>(
                reinterpret_cast<const uchar*>(rawTiles.constData() + index * 2U));
        };
        QCOMPARE(readWordAt(0U), quint16 { 0x0101U });
        QCOMPARE(readWordAt(31U), quint16 { 0x0222U });
        QCOMPARE(readWordAt(31U * 32U), quint16 { 0x0333U });
        QCOMPARE(readWordAt(31U * 32U + 31U), quint16 { 0x03FFU });
        QCOMPARE(readWordAt(3U * kArea + 31U * 32U + 31U), quint16 { 0x03FEU });

        // (3) PRG export: 2-byte LE load address ($4800) + 8,192 bytes = 8,194 bytes.
        QVERIFY(state.exportPRG(tempDir.filePath(QStringLiteral("huge.prg")), ep).isOk());
        const QByteArray prgTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("huge-tiles.prg")));
        QCOMPARE(prgTiles.size(), 8194);
        QCOMPARE(
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prgTiles.constData())),
            quint16 { 0x4800U });
        QCOMPARE(prgTiles.mid(2), rawTiles);

        // (4) ASM export: `.word` entries contain the corner 16-bit indices.
        QVERIFY(state.exportAsm(tempDir.filePath(QStringLiteral("huge.s")), ep).isOk());
        const QString asmTiles = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("huge-tiles.s"))));
        QVERIFY(asmTiles.contains(QStringLiteral(".word")));
        QVERIFY(asmTiles.contains(QStringLiteral("$0101")));
        QVERIFY(asmTiles.contains(QStringLiteral("$0222")));
        QVERIFY(asmTiles.contains(QStringLiteral("$0333")));
        QVERIFY(asmTiles.contains(QStringLiteral("$03ff")));
        QVERIFY(asmTiles.contains(QStringLiteral("$03fe")));

        // (5) C export: valid C17 `const uint16_t tiles[4096]`, syntax-checked via host compiler.
        QVERIFY(state.exportC(tempDir.filePath(QStringLiteral("huge.c")), ep).isOk());
        const QString cTilesPath = tempDir.filePath(QStringLiteral("huge-tiles.c"));
        const QString cTiles = QString::fromUtf8(ReadWholeFile(cTilesPath));
        QVERIFY(cTiles.contains(QStringLiteral("const uint16_t tiles[4096]")));
        QVERIFY(cTiles.contains(QStringLiteral("0x0101")));
        QVERIFY(cTiles.contains(QStringLiteral("0x03ff")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), cTilesPath);
    }

    // 2. 32x32 Arbitrary Text Hi-Res (2 tiles, 256 chars -> 8-bit `-tiles.bin` of 2,048 bytes).
    {
        State textState;
        std::vector<uint16_t> tileTable(2U * 1024U, uint16_t { 0U });
        tileTable[0U] = 0x41U;
        tileTable[1023U] = 0xFEU;
        tileTable[1024U + 1023U] = 0xFFU;
        QVERIFY(textState.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tileTable,
            State::CHARACTER_MODE_HIRES));

        State::ExportProperties ep = textState.exportProperties();
        ep.features = static_cast<uint16_t>(State::EXPORT_FEATURE_TILES);
        QVERIFY(textState.exportRaw(tempDir.filePath(QStringLiteral("text32.bin")), ep).isOk());
        const QByteArray rawTextTiles = ReadWholeFile(tempDir.filePath(QStringLiteral("text32-tiles.bin")));
        QCOMPARE(rawTextTiles.size(), 2048);
        QCOMPARE(static_cast<uint8_t>(rawTextTiles[0]), uint8_t { 0x41U });
        QCOMPARE(static_cast<uint8_t>(rawTextTiles[1023]), uint8_t { 0xFEU });
        QCOMPARE(static_cast<uint8_t>(rawTextTiles[2047]), uint8_t { 0xFFU });
    }
}

void TestStateExport::testSaveVChar64V6PerCharDefAndMetadataRoundTripAndV5Compat()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. Plain Text/ECM project without metadata stays v5 with zeroed reserved[4].
    {
        State plainState;
        plainState.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        plainState.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        const QString v5Path = tempDir.filePath(QStringLiteral("plain_ecm_v5.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(plainState, v5Path);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));
        const QByteArray raw = ReadWholeFile(v5Path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)));
        StateImport::VChar64Header hdr { };
        std::memcpy(&hdr, raw.constData(), sizeof(hdr));
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&ext, raw.constData() + sizeof(hdr), sizeof(ext));
        QCOMPARE(hdr.version, uint8_t { 5U });
        QCOMPARE(ext.reserved[4], uint8_t { 0U });
    }

    // 2. Full v6 Bitmap_MC + PER_CHAR_DEF + CHCL + CHMT + TLTG + TLNM round-trip.
    {
        State src;
        std::vector<uint16_t> tileTable = { 0U, 1U, 2U, 3U, 260U, 261U, 262U, 263U };
        QVERIFY(src.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(2),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tileTable,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(2),
            { State::ScreenColorMapBuffer(2U, State::kDefaultScreenColor) }));
        src.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        src.setCharColorDirect(0, 2U);
        src.setCharColorDirect(263, 14U);
        src.setCharScreenColorDirect(0, 0x73U);
        src.setCharScreenColorDirect(263, 0xA5U);
        src.setCharMaterialDirect(0, 3U);
        src.setCharMaterialDirect(263, 15U);
        src.setTileTagDirect(0, 0x42U);
        src.setTileTagDirect(1, 0xFFU);
        src.setTileNameDirect(0, QStringLiteral("Cactus"));
        src.setTileNameDirect(1, QStringLiteral("Puddle"));

        State::ExportProperties ep = src.exportProperties();
        ep.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS);
        ep.addresses[6] = 0x6400U;
        ep.addresses[7] = 0x6800U;
        src.setExportPropertiesDirect(ep);

        const QString v6Path = tempDir.filePath(QStringLiteral("full_meta_v6.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(src, v6Path);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));
        const QByteArray raw = ReadWholeFile(v6Path);
        QCOMPARE(static_cast<qint64>(raw.size()), saveRes.value());

        State dst;
        const auto loadRes = StateImport::loadVChar64(dst, v6Path);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QCOMPARE(loadRes.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(loadRes.value().warnings.isEmpty());
        QCOMPARE(dst.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(dst.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(dst.activeCharCount(), 300);
        QCOMPARE(dst.charColors()[0], uint8_t { 2U });
        QCOMPARE(dst.charColors()[263], uint8_t { 14U });
        QCOMPARE(dst.getScreenColorForChar(0), uint8_t { 0x73U });
        QCOMPARE(dst.getScreenColorForChar(263), uint8_t { 0xA5U });
        QCOMPARE(dst.getCharMaterial(0), uint8_t { 3U });
        QCOMPARE(dst.getCharMaterial(263), uint8_t { 15U });
        QCOMPARE(dst.getTileTag(0), uint8_t { 0x42U });
        QCOMPARE(dst.getTileTag(1), uint8_t { 0xFFU });
        QCOMPARE(dst.getTileName(0), QStringLiteral("Cactus"));
        QCOMPARE(dst.getTileName(1), QStringLiteral("Puddle"));
        QVERIFY((dst.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QVERIFY((dst.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(dst.exportProperties().addresses[6], uint16_t { 0x6400U });
        QCOMPARE(dst.exportProperties().addresses[7], uint16_t { 0x6800U });
    }

    // 3. Text project with only CHMT/TLTG export flags & custom addresses (all zero values -> count == 0).
    {
        State src;
        State::ExportProperties ep = src.exportProperties();
        ep.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS);
        ep.addresses[6] = 0x7000U;
        ep.addresses[7] = 0x7400U;
        src.setExportPropertiesDirect(ep);

        const QString v6Path = tempDir.filePath(QStringLiteral("flags_only_v6.vchar64proj"));
        const auto saveRes = StateExport::saveVChar64(src, v6Path);
        QVERIFY2(saveRes.isOk(), qPrintable(saveRes.isOk() ? QString() : saveRes.error().detail));

        State dst;
        const auto loadRes = StateImport::loadVChar64(dst, v6Path);
        QVERIFY2(loadRes.isOk(), qPrintable(loadRes.isOk() ? QString() : loadRes.error().detail));
        QVERIFY(dst.charMaterials().empty());
        QVERIFY(dst.tileTags().empty());
        QVERIFY((dst.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QVERIFY((dst.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(dst.exportProperties().addresses[6], uint16_t { 0x7000U });
        QCOMPARE(dst.exportProperties().addresses[7], uint16_t { 0x7400U });
    }
}

void TestStateExport::testExportPerCharDefColorsMaterialsTileTagsAndNamedTileComments()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // 1. ECM mode + PER_CHAR_DEF: `-colors` and `-materials` MUST export all 256 bytes
    //    (preserving ECM banks 1..3 at 64..255), and `-tile-tags` exports maxTiles() bytes
    //    across RAW, PRG, ASM, and C.
    {
        State ecm;
        std::vector<uint16_t> tileTable = {
            0x00U,
            0x41U,
            0x82U,
            0xC3U, // tile 0
            0x01U,
            0x42U,
            0x83U,
            0xC4U, // tile 1
            0x02U,
            0x43U,
            0x84U,
            0xC5U, // tile 2
        };
        QVERIFY(ecm.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 1),
            { State::MapBuffer { 0U, 1U, 2U } },
            { },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 },
            tileTable,
            State::CHARACTER_MODE_EXTENDED_COLOR));
        ecm.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        ecm.setCharColorDirect(0x00, 3U);
        ecm.setCharColorDirect(0xC3, 14U); // ECM bank 3!
        ecm.setCharMaterialDirect(0x00, 2U);
        ecm.setCharMaterialDirect(0xC3, 11U); // ECM bank 3!
        ecm.setTileTagDirect(0, 10U);
        ecm.setTileTagDirect(1, 20U);
        ecm.setTileTagDirect(2, 250U);

        State::ExportProperties ep = ecm.exportProperties();
        ep.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS
            | State::EXPORT_FEATURE_TILES);
        ep.addresses[2] = 0x4410U;
        ep.addresses[6] = 0x5420U;
        ep.addresses[7] = 0x5830U;

        // Export unnamed RAW & PRG first to compare against named RAW & PRG below.
        const QString rawUnnamedBase = tempDir.filePath(QStringLiteral("ecm_unnamed.bin"));
        QVERIFY(ecm.exportRaw(rawUnnamedBase, ep).isOk());
        const QByteArray rawColors = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-colors.bin")));
        const QByteArray rawMaterials = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-materials.bin")));
        const QByteArray rawTags = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-tile-tags.bin")));
        const QByteArray rawTilesUnnamed = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-tiles.bin")));

        QCOMPARE(rawColors.size(), 256);
        QCOMPARE(static_cast<uint8_t>(rawColors[0x00]), uint8_t { 3U });
        QCOMPARE(static_cast<uint8_t>(rawColors[0xC3]), uint8_t { 14U });
        QCOMPARE(rawMaterials.size(), 256);
        QCOMPARE(static_cast<uint8_t>(rawMaterials[0x00]), uint8_t { 2U });
        QCOMPARE(static_cast<uint8_t>(rawMaterials[0xC3]), uint8_t { 11U });
        QCOMPARE(rawTags.size(), 3);
        QCOMPARE(static_cast<uint8_t>(rawTags[0]), uint8_t { 10U });
        QCOMPARE(static_cast<uint8_t>(rawTags[1]), uint8_t { 20U });
        QCOMPARE(static_cast<uint8_t>(rawTags[2]), uint8_t { 250U });

        const QString prgUnnamedBase = tempDir.filePath(QStringLiteral("ecm_unnamed.prg"));
        QVERIFY(ecm.exportPRG(prgUnnamedBase, ep).isOk());
        const QByteArray prgMaterials = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-materials.prg")));
        const QByteArray prgTags = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-tile-tags.prg")));
        const QByteArray prgTilesUnnamed = ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_unnamed-tiles.prg")));
        QCOMPARE(prgMaterials.size(), 2 + 256);
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prgMaterials.constData())), quint16 { 0x5420U });
        QCOMPARE(static_cast<uint8_t>(prgMaterials[2 + 0xC3]), uint8_t { 11U });
        QCOMPARE(prgTags.size(), 2 + 3);
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prgTags.constData())), quint16 { 0x5830U });
        QCOMPARE(static_cast<uint8_t>(prgTags[2 + 2]), uint8_t { 250U });

        // Now add tile names (including adversarial C comment delimiters) and export RAW, PRG, ASM, C.
        ecm.setTileNameDirect(0, QStringLiteral("Cactus"));
        ecm.setTileNameDirect(1, QString()); // unnamed tile must not emit a name comment
        ecm.setTileNameDirect(2, QStringLiteral("Foo*/Bar/*Baz"));

        const QString rawNamedBase = tempDir.filePath(QStringLiteral("ecm_named.bin"));
        QVERIFY(ecm.exportRaw(rawNamedBase, ep).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-tiles.bin"))), rawTilesUnnamed);

        const QString prgNamedBase = tempDir.filePath(QStringLiteral("ecm_named.prg"));
        QVERIFY(ecm.exportPRG(prgNamedBase, ep).isOk());
        QCOMPARE(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-tiles.prg"))), prgTilesUnnamed);

        const QString asmBase = tempDir.filePath(QStringLiteral("ecm_named.asm"));
        QVERIFY(ecm.exportAsm(asmBase, ep).isOk());
        const QString asmMaterials = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-materials.asm"))));
        const QString asmTags = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-tile-tags.asm"))));
        const QString asmTiles = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-tiles.asm"))));
        QVERIFY(asmMaterials.contains(QStringLiteral("MATERIALS_COUNT = 256")));
        QVERIFY(asmTags.contains(QStringLiteral("TILE_TAGS_COUNT = 3")));
        QVERIFY(asmTiles.contains(QStringLiteral("; Tile 0: Cactus\n")));
        QVERIFY(!asmTiles.contains(QStringLiteral("; Tile 1:")));
        QVERIFY(asmTiles.contains(QStringLiteral("; Tile 2: Foo*/Bar/*Baz\n")));
        QVERIFY(asmTiles.contains(QStringLiteral("TILES_COUNT = 12")));

        const QString cBase = tempDir.filePath(QStringLiteral("ecm_named.c"));
        QVERIFY(ecm.exportC(cBase, ep).isOk());
        const QString cMaterials = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-materials.c"))));
        const QString cTags = QString::fromUtf8(ReadWholeFile(tempDir.filePath(QStringLiteral("ecm_named-tile-tags.c"))));
        const QString cTilesPath = tempDir.filePath(QStringLiteral("ecm_named-tiles.c"));
        const QString cTiles = QString::fromUtf8(ReadWholeFile(cTilesPath));
        QVERIFY(cMaterials.contains(QStringLiteral("const uint8_t materials[256] = {")));
        QVERIFY(cTags.contains(QStringLiteral("const uint8_t tile_tags[3] = {")));
        QVERIFY(cTiles.contains(QStringLiteral("/* Tile 0: Cactus */\n")));
        QVERIFY(!cTiles.contains(QStringLiteral("/* Tile 1:")));
        QVERIFY(cTiles.contains(QStringLiteral("/* Tile 2: Foo_Bar_Baz */\n")));
        QVERIFY(!cTiles.contains(QStringLiteral("Foo*/")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), cTilesPath);
    }

    // 2. Bitmap_MC + PER_CHAR_DEF: `-screen-colors` exports activeCharCount() bytes of _charScreenColors.
    {
        State bmp;
        QVERIFY(bmp.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(4),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0U, 1U, 298U, 299U },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(4),
            { State::ScreenColorMapBuffer(2U, State::kDefaultScreenColor) }));
        bmp.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        bmp.setCharScreenColorDirect(0, 0x24U);
        bmp.setCharScreenColorDirect(299, 0xD8U);

        State::ExportProperties ep = bmp.exportProperties();
        ep.features = static_cast<uint16_t>(State::EXPORT_FEATURE_SCREEN_COLORS);
        const QString bmpBase = tempDir.filePath(QStringLiteral("bmp_perchar.bin"));
        QVERIFY(bmp.exportRaw(bmpBase, ep).isOk());
        const QByteArray rawScr = ReadWholeFile(tempDir.filePath(QStringLiteral("bmp_perchar-screen-colors.bin")));
        QCOMPARE(rawScr.size(), 300);
        QCOMPARE(static_cast<uint8_t>(rawScr[0]), uint8_t { 0x24U });
        QCOMPARE(static_cast<uint8_t>(rawScr[299]), uint8_t { 0xD8U });
    }
}

void TestStateExport::testSaveVChar64PromotesToV6ForCustomAddresses4()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State src;
    State::ExportProperties ep = src.exportProperties();
    ep.addresses[4] = 0x6000U;
    src.setExportPropertiesDirect(ep);

    const QString path = temp_dir.filePath(QStringLiteral("custom_addr4.vchar64proj"));
    const auto save_res = StateExport::saveVChar64(src, path);
    QVERIFY2(save_res.isOk(), qPrintable(save_res.isOk() ? QString() : save_res.error().detail));

    const QByteArray raw = ReadWholeFile(path);
    QVERIFY(raw.size() >= 6);
    QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 6U });

    State dst;
    const auto load_res = StateImport::loadVChar64(dst, path);
    QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
    QCOMPARE(dst.exportProperties().addresses[4], uint16_t { 0x6000U });
}

void TestStateExport::testSaveTilesAsm16AndC16AndStateExportByteCounts()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Direct verification of StateExport::saveTilesAsm16 and saveTilesC16 with sanitized named tile comments.
    {
        const std::vector<uint16_t> words = { 0x0001U, 0x0102U, 0x0203U, 0x03FFU };
        const std::vector<QString> tile_names = {
            QStringLiteral("Hero_Top"),
            QStringLiteral("Bad*/Name"),
        };

        const QString asm_path = temp_dir.filePath(QStringLiteral("tiles16.s"));
        const auto asm_res = StateExport::saveTilesAsm16(
            asm_path,
            words.data(),
            words.size(),
            2U,
            tile_names,
            QStringLiteral("tiles16"));
        QVERIFY2(asm_res.isOk(), qPrintable(asm_res.isOk() ? QString() : asm_res.error().detail));
        const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
        QVERIFY(asm_text.contains(QStringLiteral("; Tile 0: Hero_Top\n")));
        QVERIFY(asm_text.contains(QStringLiteral(".word $0001,$0102\t; 0\n")));
        QVERIFY(asm_text.contains(QStringLiteral("; Tile 1: Bad*/Name\n")));
        QVERIFY(asm_text.contains(QStringLiteral(".word $0203,$03ff\t; 2\n")));

        const QString c_path = temp_dir.filePath(QStringLiteral("tiles16.c"));
        const auto c_res = StateExport::saveTilesC16(
            c_path,
            words.data(),
            words.size(),
            2U,
            tile_names,
            QStringLiteral("tiles16"));
        QVERIFY2(c_res.isOk(), qPrintable(c_res.isOk() ? QString() : c_res.error().detail));
        const QString c_text = QString::fromUtf8(ReadWholeFile(c_path));
        QVERIFY(c_text.contains(QStringLiteral("const uint16_t tiles16[4] = {\n")));
        QVERIFY(c_text.contains(QStringLiteral("/* Tile 0: Hero_Top */\n")));
        QVERIFY(c_text.contains(QStringLiteral("0x0001, 0x0102,\n")));
        QVERIFY(c_text.contains(QStringLiteral("/* Tile 1: Bad_Name */\n")));
        QVERIFY(!c_text.contains(QStringLiteral("Bad*/")));
        QVERIFY(c_text.contains(QStringLiteral("0x0203, 0x03ff\n")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_path);
    }

    // 2. State::exportTilesByteCount(), exportScreenColorsByteCount(), and exportKerningByteCount()
    //    must match actual exported raw binary payload lengths across Text, Bitmap PER_TILE,
    //    Bitmap PER_CHAR, and Bitmap PER_CHAR_DEF modes.
    {
        State text_state;
        QCOMPARE(text_state.exportScreenColorsByteCount(), static_cast<size_t>(0U));
        QCOMPARE(text_state.exportKerningByteCount(), static_cast<size_t>(0U));

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.resize(8U);
        kerning.glyphs[0].advanceWidth = 6U;
        text_state.setFontKerningDirect(kerning);
        QVERIFY(text_state.exportKerningByteCount() > 0U);

        State::ExportProperties text_ep = text_state.exportProperties();
        text_ep.features = static_cast<uint16_t>(State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_KERNING);
        const QString text_base = temp_dir.filePath(QStringLiteral("text_counts.bin"));
        QVERIFY(text_state.exportRaw(text_base, text_ep).isOk());
        QCOMPARE(
            static_cast<size_t>(ReadWholeFile(temp_dir.filePath(QStringLiteral("text_counts-tiles.bin"))).size()),
            text_state.exportTilesByteCount());
        QCOMPARE(
            static_cast<size_t>(ReadWholeFile(temp_dir.filePath(QStringLiteral("text_counts-kerning.bin"))).size()),
            text_state.exportKerningByteCount());
    }
    {
        State bmp;
        QVERIFY(bmp.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(4),
            QSize(5, 3),
            { State::MapBuffer(15U, 0U) },
            { State::ColorMapBuffer(15U, 1U) },
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0U, 1U, 2U, 3U, 4U, 5U, 298U, 299U },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(4),
            { State::ScreenColorMapBuffer(15U, 0x35U) }));

        // 4 tiles x (2x1) x 2 bytes/char (activeCharCount == 300 > 256) = 16 bytes
        QCOMPARE(bmp.exportTilesByteCount(), static_cast<size_t>(16U));

        for (const State::ForegroundColorMode fg_mode : {
                 State::FOREGROUND_COLOR_PER_TILE,
                 State::FOREGROUND_COLOR_PER_CHAR,
                 State::FOREGROUND_COLOR_PER_CHAR_DEF,
             }) {
            bmp.setForegroundColorModeDirect(fg_mode);
            State::ExportProperties ep = bmp.exportProperties();
            ep.features = static_cast<uint16_t>(
                State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_SCREEN_COLORS);
            const QString base = temp_dir.filePath(
                QStringLiteral("bmp_counts_%1.bin").arg(static_cast<int>(fg_mode)));
            QVERIFY(bmp.exportRaw(base, ep).isOk());
            QCOMPARE(
                static_cast<size_t>(
                    ReadWholeFile(State::filenameFixSuffix(base, State::EXPORT_FEATURE_TILES)).size()),
                bmp.exportTilesByteCount());
            QCOMPARE(
                static_cast<size_t>(
                    ReadWholeFile(State::filenameFixSuffix(base, State::EXPORT_FEATURE_SCREEN_COLORS)).size()),
                bmp.exportScreenColorsByteCount());
        }
    }
}

QTEST_GUILESS_MAIN(TestStateExport)
#include "tst_stateexport.moc"
