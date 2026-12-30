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

// Headless QTest suite verifying StateExport formats, C17 validity, and
// QSaveFile atomicity.
//
// Tests .vchar64proj zeroed-padding and little-endian determinism (even with
// 0xCD-dirtied call stacks), raw binary and .prg 16-bit load-address headers,
// 6502 .s assembly output, valid non-empty C array codegen (compiled via host
// C17 compiler when available), multi-dot suffix replacement, and QSaveFile
// transactional rollback preserving existing target files on failure.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QImage>
#include <QLatin1Char>
#include <QObject>
#include <QPoint>
#include <QRegularExpression>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUndoStack>
#include <QtEndian>
#include <QtGlobal>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/asmdialect.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::FindC17Compiler;
using ::vchar64::test::ReadWholeFile;
using ::vchar64::test::VerifyC17SyntaxWithHostCompiler;

// Scribbles 0xCD across a 512-byte stack frame so subsequent saveVChar64()
// calls prove that reserved header padding bytes are explicitly zeroed.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void DirtyCallStack()
{
    volatile uint8_t trash[512];
    for (size_t i = 0; i < sizeof(trash); ++i) {
        trash[i] = 0xCDU;
    }
    static_cast<void>(trash[0]);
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
    void testWideMapEntitiesSentinelAndTriggerZonesBinaryAndAsm();
    void testSaveKerningAsmRespectsAsmDialects();
    void testBundledMultiMapEntitiesDeduplicatesConstantsAndSingleUndoStep();
    void testCollidingMaterialAndEntityMacrosAndEmptyMaterialsC();
    void testRoomSlicedExportEmitsRoomColorsTable();
    void testMultiBankExportRawAsmCPngAndRoomBanksTable();
    void testWave1RoomBanksCommentSanitization();
    void testWave2MultiBankCharMaterialsAndTileTagsExport();
    void testWave3RoomTableAtomicityLfAndMultiDotBankPaths();
    void testPerBankHeterogeneousExportsRawAsmCAndBankModes();
    void testSingleBankNonBitmapSkipsScreenColorsUnbundledAndBundled();
    void testRoomSlicedDirectStreamAndDialectIndentation();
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
    State::MapBuffer map_cells(37U * 19U, 0U);
    for (size_t i = 0; i < map_cells.size(); ++i) {
        map_cells[i] = static_cast<uint16_t>((i * 11U + 3U) % 42U);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 3), 42 }));
    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(37, 19), map_cells));
    state.setPenColorDirect(0, 2U);
    state.setPenColorDirect(1, 5U);
    state.setPenColorDirect(2, 8U);
    state.setPenColorDirect(3, 14U);
    state.setMulticolorModeDirect(true);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::ExportProperties export_properties { };
    export_properties.addresses[0] = 0x3800U;
    export_properties.addresses[1] = 0x4400U;
    export_properties.addresses[2] = 0xD800U;
    export_properties.addresses[3] = 0x4800U;
    export_properties.format = State::EXPORT_FORMAT_C;
    export_properties.features = State::EXPORT_FEATURE_ALL;
    export_properties.mapWidth = State::MapExportWidth::kAuto;
    state.setExportPropertiesDirect(export_properties);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("project.vchar64proj"));

    DirtyCallStack();
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
    QVERIFY(save_result.isOk());

    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 37LL * 19LL); // 3,758 bytes.
    QCOMPARE(save_result.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));

    const auto byte_at = [&](qsizetype offset) -> uint8_t {
        return static_cast<uint8_t>(raw.at(offset));
    };

    QCOMPARE(raw.left(5), QByteArray("VChar"));
    QCOMPARE(byte_at(5), static_cast<uint8_t>(6U));
    QCOMPARE(byte_at(6), static_cast<uint8_t>(2U));
    QCOMPARE(byte_at(7), static_cast<uint8_t>(5U));
    QCOMPARE(byte_at(8), static_cast<uint8_t>(8U));
    QCOMPARE(byte_at(9), static_cast<uint8_t>(14U));
    QCOMPARE(byte_at(10), static_cast<uint8_t>(1U)); // vic_res
    // num_chars = 256 LE -> {0x00, 0x01}.
    QCOMPARE(byte_at(11), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(12), static_cast<uint8_t>(0x01U));
    QCOMPARE(byte_at(13), static_cast<uint8_t>(2U));
    QCOMPARE(byte_at(14), static_cast<uint8_t>(3U));
    QCOMPARE(byte_at(15), static_cast<uint8_t>(42U));
    QCOMPARE(byte_at(16), static_cast<uint8_t>(1U)); // FOREGROUND_COLOR_PER_TILE
    // map_width = 37 LE -> {0x25, 0x00}; map_height = 19 LE -> {0x13, 0x00}.
    QCOMPARE(byte_at(17), static_cast<uint8_t>(0x25U));
    QCOMPARE(byte_at(18), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(19), static_cast<uint8_t>(0x13U));
    QCOMPARE(byte_at(20), static_cast<uint8_t>(0x00U));
    // Addresses LE: 0x3800, 0x4400, 0xD800.
    QCOMPARE(byte_at(21), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(22), static_cast<uint8_t>(0x38U));
    QCOMPARE(byte_at(23), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(24), static_cast<uint8_t>(0x44U));
    QCOMPARE(byte_at(25), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(26), static_cast<uint8_t>(0xD8U));
    QCOMPARE(byte_at(27), static_cast<uint8_t>(State::EXPORT_FEATURE_ALL));
    QCOMPARE(byte_at(28), static_cast<uint8_t>(State::EXPORT_FORMAT_C));
    QCOMPARE(byte_at(29), static_cast<uint8_t>(State::KEYBOARD_MAPPING_ATARI8));
    // Unconditional v6 writes default PEN_BACKGROUND3 (6U) at byte 30 and num_maps (1U) at byte 31.
    QCOMPARE(byte_at(30), static_cast<uint8_t>(6U));
    QCOMPARE(byte_at(31), static_cast<uint8_t>(1U));
    // Bytes 32..47: VChar64V5ExtHeader (layout=0, width=1, num_tiles=42 LE, colors=256 LE,
    // addr_tiles=0x4800 LE, map_width=0, tile_table_cell_width=1, has_screen_colors=0,
    // addr_screen_colors=0x4C00 LE, v6_flags=0, 2 zero reserved).
    QCOMPARE(byte_at(32), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(33), static_cast<uint8_t>(1U));
    QCOMPARE(byte_at(34), static_cast<uint8_t>(42U));
    QCOMPARE(byte_at(35), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(36), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(37), static_cast<uint8_t>(0x01U));
    QCOMPARE(byte_at(38), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(39), static_cast<uint8_t>(0x48U));
    QCOMPARE(byte_at(40), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(41), static_cast<uint8_t>(1U));
    QCOMPARE(byte_at(42), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(43), static_cast<uint8_t>(0x00U));
    QCOMPARE(byte_at(44), static_cast<uint8_t>(0x4CU));
    QCOMPARE(byte_at(45), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(46), static_cast<uint8_t>(0U));
    QCOMPARE(byte_at(47), static_cast<uint8_t>(0U));

    State reloaded;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, path);
    QVERIFY(load_result.isOk());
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
    State::MapBuffer map_cells(10U * 8U, 0U);
    for (size_t i = 0; i < map_cells.size(); ++i) {
        map_cells[i] = static_cast<uint16_t>((i * 7U + 1U) % 64U);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(10, 8), map_cells));
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setPenColorDirect(State::PEN_BACKGROUND, 1U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 7U);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::ExportProperties export_properties { };
    export_properties.addresses[0] = 0x2000U;
    export_properties.addresses[1] = 0x2800U;
    export_properties.addresses[2] = 0xD800U;
    export_properties.format = State::EXPORT_FORMAT_ASM;
    export_properties.features = State::EXPORT_FEATURE_ALL;
    state.setExportPropertiesDirect(export_properties);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("ecm_project.vchar64proj"));

    DirtyCallStack();
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
    QVERIFY(save_result.isOk());
    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 80LL); // 2,512 bytes.
    QCOMPARE(save_result.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));
    QCOMPARE(static_cast<uint8_t>(raw.at(5)), static_cast<uint8_t>(6U));
    QCOMPARE(static_cast<uint8_t>(raw.at(10)), static_cast<uint8_t>(2U));
    QCOMPARE(static_cast<uint8_t>(raw.at(30)), static_cast<uint8_t>(7U));
    QCOMPARE(static_cast<uint8_t>(raw.at(31)), static_cast<uint8_t>(1U));

    State reloaded;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, path);
    QVERIFY(load_result.isOk());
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
    export_properties.features = State::EXPORT_FEATURE_V5_VALID_MASK;
    state.setExportPropertiesDirect(export_properties);
    const QString full_ecm_path = temp_dir.filePath(QStringLiteral("ecm_full_flag.vchar64proj"));
    DirtyCallStack();
    QVERIFY(StateExport::saveVChar64(state, full_ecm_path).isOk());
    const QByteArray full_ecm_raw = ReadWholeFile(full_ecm_path);
    QCOMPARE(static_cast<uint8_t>(full_ecm_raw.at(27)), static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK));

    State reloaded_full_ecm;
    QVERIFY(StateImport::loadVChar64(reloaded_full_ecm, full_ecm_path).isOk());
    QCOMPARE(reloaded_full_ecm.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));

    // Switching back to Hi-Res still emits v6, preserving $D024 (7U), num_maps (1U), and bit 3/4 flags.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    const QString hires_path = temp_dir.filePath(QStringLiteral("hires_again.vchar64proj"));
    DirtyCallStack();
    QVERIFY(StateExport::saveVChar64(state, hires_path).isOk());
    const QByteArray hires_raw = ReadWholeFile(hires_path);
    QCOMPARE(static_cast<uint8_t>(hires_raw.at(5)), static_cast<uint8_t>(6U));
    QCOMPARE(static_cast<uint8_t>(hires_raw.at(10)), static_cast<uint8_t>(0U));
    QCOMPARE(static_cast<uint8_t>(hires_raw.at(27)), static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
    QCOMPARE(static_cast<uint8_t>(hires_raw.at(30)), static_cast<uint8_t>(7U));
    QCOMPARE(static_cast<uint8_t>(hires_raw.at(31)), static_cast<uint8_t>(1U));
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
    std::vector<State::ColorMapBuffer> color_maps(3U, State::ColorMapBuffer(20U, 0U));
    for (size_t map_index = 0; map_index < maps.size(); ++map_index) {
        for (size_t cell = 0; cell < maps[map_index].size(); ++cell) {
            maps[map_index][cell] = static_cast<uint16_t>(map_index * 0x40U + cell);
            color_maps[map_index][cell] = static_cast<uint8_t>((map_index * 5U + cell) & 0x0FU);
        }
    }

    QVERIFY(state.assignImportedBuffers(charset, colors, QSize(5, 4), maps, color_maps));
    state.setMapIndex(2);
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 12U);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    State::ExportProperties export_properties { };
    export_properties.addresses[0] = 0x2000U;
    export_properties.addresses[1] = 0x4000U;
    export_properties.addresses[2] = 0xD800U;
    export_properties.format = State::EXPORT_FORMAT_ASM;
    export_properties.features = State::EXPORT_FEATURE_V5_VALID_MASK;
    state.setExportPropertiesDirect(export_properties);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("multimap_3.vchar64proj"));

    DirtyCallStack();
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
    QVERIFY(save_result.isOk());
    constexpr qint64 kExpectedBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 3LL * 20LL); // 2,472 bytes.
    QCOMPARE(save_result.value(), kExpectedBytes);

    const QByteArray raw = ReadWholeFile(path);
    QCOMPARE(raw.size(), static_cast<qsizetype>(kExpectedBytes));
    QCOMPARE(static_cast<uint8_t>(raw.at(5)), static_cast<uint8_t>(6U));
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

    // Round-trip 255 maps (2x2 each).
    std::vector<State::MapBuffer> max_maps(
        static_cast<size_t>(State::kMaxMaps),
        State::MapBuffer(4U, 0U));
    std::vector<State::ColorMapBuffer> max_color_maps(
        static_cast<size_t>(State::kMaxMaps),
        State::ColorMapBuffer(4U, 0U));
    for (size_t map_index = 0; map_index < max_maps.size(); ++map_index) {
        for (size_t cell = 0; cell < 4U; ++cell) {
            max_maps[map_index][cell] = static_cast<uint16_t>((map_index + cell * 3U) & 0xFFU);
            max_color_maps[map_index][cell] = static_cast<uint8_t>((map_index * 7U + cell) & 0x0FU);
        }
    }

    State max_state;
    QVERIFY(max_state.assignImportedBuffers(charset, colors, QSize(2, 2), max_maps, max_color_maps));
    const QString max_path = temp_dir.filePath(QStringLiteral("multimap_255.vchar64proj"));

    DirtyCallStack();
    const vchar64::Result<qint64> save_max_result = StateExport::saveVChar64(max_state, max_path);
    QVERIFY(save_max_result.isOk());
    constexpr qint64 kExpectedMaxBytes = 32LL + 16LL + 2048LL + 256LL + (2LL * 255LL * 4LL); // 4,392 bytes.
    QCOMPARE(save_max_result.value(), kExpectedMaxBytes);

    const QByteArray max_raw = ReadWholeFile(max_path);
    QCOMPARE(static_cast<uint8_t>(max_raw.at(31)), static_cast<uint8_t>(255U));

    State reloaded_max;
    QVERIFY(StateImport::loadVChar64(reloaded_max, max_path).isOk());
    QCOMPARE(reloaded_max.getMapCount(), 255);
    QCOMPARE(reloaded_max.maps(), max_state.maps());
    QCOMPARE(reloaded_max.colorMaps(), max_state.colorMaps());
}

void TestStateExport::testSaveVChar64V5NonDestructiveColorMapsAcrossModesAndMasking()
{
    State state;
    std::vector<State::MapBuffer> maps = {
        State::MapBuffer(20U, 0x20U),
        State::MapBuffer(20U, 0x21U),
    };
    std::vector<State::ColorMapBuffer> expected_color_maps = {
        State::ColorMapBuffer(20U, 0U),
        State::ColorMapBuffer(20U, 0U),
    };
    for (size_t cell = 0; cell < 20U; ++cell) {
        expected_color_maps[0][cell] = static_cast<uint8_t>((cell + 1U) & 0x0FU);
        expected_color_maps[1][cell] = static_cast<uint8_t>((15U - (cell % 15U)) & 0x0FU);
    }

    QVERIFY(state.replaceMaps(QSize(5, 4), maps, expected_color_maps));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto verify_disk_color_tail_masked = [](const QByteArray& raw, qsizetype expected_tail_bytes) {
        QCOMPARE(raw.size(), static_cast<qsizetype>(32 + 16 + 2048 + 256) + expected_tail_bytes * 2);
        const qsizetype tail_start = raw.size() - expected_tail_bytes;
        for (qsizetype i = tail_start; i < raw.size(); ++i) {
            QVERIFY(static_cast<uint8_t>(raw.at(i)) <= 0x0FU);
        }
    };

    // 1. Switch temporarily to FOREGROUND_COLOR_GLOBAL and save -> reload -> colorMaps preserved.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    const QString global_path = temp_dir.filePath(QStringLiteral("nondestructive_global.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, global_path).isOk());
    verify_disk_color_tail_masked(ReadWholeFile(global_path), 40);

    State reloaded_global;
    QVERIFY(StateImport::loadVChar64(reloaded_global, global_path).isOk());
    QCOMPARE(reloaded_global.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(reloaded_global.colorMaps(), expected_color_maps);

    // 2. Switch to FOREGROUND_COLOR_PER_TILE, save -> reload -> colorMaps still intact,
    //    and switching back to FOREGROUND_COLOR_PER_CHAR restores exact cell colors.
    reloaded_global.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    const QString per_tile_path = temp_dir.filePath(QStringLiteral("nondestructive_pertile.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(reloaded_global, per_tile_path).isOk());
    verify_disk_color_tail_masked(ReadWholeFile(per_tile_path), 40);

    State reloaded_per_tile;
    QVERIFY(StateImport::loadVChar64(reloaded_per_tile, per_tile_path).isOk());
    QCOMPARE(reloaded_per_tile.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
    QCOMPARE(reloaded_per_tile.colorMaps(), expected_color_maps);

    reloaded_per_tile.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(reloaded_per_tile.colorMaps(), expected_color_maps);
}

void TestStateExport::testExportFeatureCharColorsRawPrgAsmCAllMapsAndCurrentMapOnly()
{
    State state;
    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
    state.setTileColorsDirect(tile_colors.data(), tile_colors.size());

    std::vector<State::MapBuffer> maps = {
        { 0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U },
        { 0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U },
        { 0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U },
    };
    std::vector<State::ColorMapBuffer> color_maps = {
        { 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U },
        { 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU },
        { 0x0DU, 0x0EU, 0x0FU, 0x01U, 0x02U, 0x03U },
    };
    QVERIFY(state.replaceMaps(QSize(3, 2), maps, color_maps));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setMapIndex(1);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto expected_bytes = [](const State::ColorMapBuffer& color_map) {
        return QByteArray(
            reinterpret_cast<const char*>(color_map.data()),
            static_cast<qsizetype>(color_map.size()));
    };

    // 1. All maps (EXPORT_FEATURE_ALL | EXPORT_FEATURE_CHAR_COLORS, bit 4 clear).
    {
        State::ExportProperties export_properties { };
        export_properties.addresses[0] = 0x3800U;
        export_properties.addresses[1] = 0x4400U;
        export_properties.addresses[2] = 0xD800U;
        export_properties.features = State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CHAR_COLORS;

        // RAW.
        export_properties.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("game.raw")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-charset.raw"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("game-colors.raw"))).size(), 256);
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-char-colors.raw"))));
        for (int i = 0; i < 3; ++i) {
            const QString map_path = temp_dir.filePath(QStringLiteral("game-map0%1.raw").arg(i + 1));
            const QString char_colors_path = temp_dir.filePath(QStringLiteral("game-char-colors0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(map_path));
            QVERIFY(QFileInfo::exists(char_colors_path));
            QCOMPARE(ReadWholeFile(char_colors_path), expected_bytes(state.colorMapAt(i)));
        }

        // PRG.
        export_properties.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(temp_dir.filePath(QStringLiteral("game.prg")), export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("game-colors.prg"))).size(), 258);
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-char-colors.prg"))));
        for (int i = 0; i < 3; ++i) {
            const QString char_colors_path = temp_dir.filePath(QStringLiteral("game-char-colors0%1.prg").arg(i + 1));
            const QByteArray raw = ReadWholeFile(char_colors_path);
            QCOMPARE(raw.size(), static_cast<qsizetype>(8));
            QCOMPARE(static_cast<uint8_t>(raw.at(0)), static_cast<uint8_t>(0x00U));
            QCOMPARE(static_cast<uint8_t>(raw.at(1)), static_cast<uint8_t>(0xD8U));
            QCOMPARE(raw.mid(2), expected_bytes(state.colorMapAt(i)));
        }

        // ASM.
        export_properties.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(temp_dir.filePath(QStringLiteral("game.s")), export_properties).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-char-colors.s"))));
        for (int i = 0; i < 3; ++i) {
            const QString char_colors_path = temp_dir.filePath(QStringLiteral("game-char-colors0%1.s").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(char_colors_path));
            QVERIFY(text.contains(QStringLiteral("char_colors0%1\n").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("CHAR_COLORS0%1_COUNT = 6").arg(i + 1)));
        }

        // C (including strict C17 syntax compile check).
        export_properties.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(temp_dir.filePath(QStringLiteral("game.c")), export_properties).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-char-colors.c"))));
        const QString compiler = FindC17Compiler();
        QStringList c_paths;
        for (int i = 0; i < 3; ++i) {
            const QString char_colors_path = temp_dir.filePath(QStringLiteral("game-char-colors0%1.c").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(char_colors_path));
            QVERIFY(text.contains(QStringLiteral("const uint8_t char_colors0%1[6]").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("#define CHAR_COLORS0%1_COUNT 6").arg(i + 1)));
            c_paths.append(char_colors_path);
        }
        VerifyC17SyntaxWithHostCompiler(compiler, c_paths);
    }

    // 2. Current map only (EXPORT_FEATURE_CHAR_COLORS | EXPORT_FEATURE_CURRENT_MAP_ONLY, active mapIndex = 1).
    {
        State::ExportProperties export_properties { };
        export_properties.addresses[2] = 0xD800U;
        export_properties.features = State::EXPORT_FEATURE_CHAR_COLORS | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;

        // RAW.
        export_properties.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("cur.raw")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors.raw"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors01.raw"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-char-colors.raw"))), expected_bytes(state.colorMapAt(1)));

        // PRG.
        export_properties.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(temp_dir.filePath(QStringLiteral("cur.prg")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors.prg"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors01.prg"))));
        const QByteArray current_prg = ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-char-colors.prg")));
        QCOMPARE(static_cast<uint8_t>(current_prg.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(current_prg.at(1)), static_cast<uint8_t>(0xD8U));
        QCOMPARE(current_prg.mid(2), expected_bytes(state.colorMapAt(1)));

        // ASM.
        export_properties.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(temp_dir.filePath(QStringLiteral("cur.s")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors.s"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors01.s"))));
        const QString asm_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-char-colors.s"))));
        QVERIFY(asm_text.contains(QStringLiteral("char_colors\n")));
        QVERIFY(asm_text.contains(QStringLiteral("CHAR_COLORS_COUNT = 6")));

        // C.
        export_properties.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(temp_dir.filePath(QStringLiteral("cur.c")), export_properties).isOk());
        const QString current_c_path = temp_dir.filePath(QStringLiteral("cur-char-colors.c"));
        QVERIFY(QFileInfo::exists(current_c_path));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-char-colors01.c"))));
        const QString c_text = QString::fromUtf8(ReadWholeFile(current_c_path));
        QVERIFY(c_text.contains(QStringLiteral("const uint8_t char_colors[6]")));
        QVERIFY(c_text.contains(QStringLiteral("#define CHAR_COLORS_COUNT 6")));
        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), current_c_path);
    }

    // 3. Quick Export (State::export_()) updates cur-map / cur-char-colors when active map changes.
    {
        State::ExportProperties export_properties { };
        export_properties.format = State::EXPORT_FORMAT_RAW;
        export_properties.features = State::EXPORT_FEATURE_CHAR_COLORS | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;
        state.setExportPropertiesDirect(export_properties);

        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("quick.raw")), export_properties).isOk());
        QVERIFY(QFile::remove(temp_dir.filePath(QStringLiteral("quick-char-colors.raw"))));

        state.setMapIndex(2);
        QVERIFY(state.export_().isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("quick-char-colors.raw"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("quick-char-colors01.raw"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("quick-char-colors.raw"))), expected_bytes(state.colorMapAt(2)));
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
    // Regression guard: user's "-char" stem must not be stripped.
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("my-char.raw"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("my-char-map.raw"));

    // mapFilenameFixSuffix for both EXPORT_FEATURE_MAP and EXPORT_FEATURE_CHAR_COLORS.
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

    State::ExportProperties export_properties { };
    export_properties.addresses[0] = 0x2000U;
    export_properties.features = State::EXPORT_FEATURE_CHARSET;

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. RAW (512 bytes).
    {
        const QString base_path = temp_dir.filePath(QStringLiteral("ecm.raw"));
        QVERIFY(state.exportRaw(base_path, export_properties).isOk());
        const QByteArray disk = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm-charset.raw")));
        QCOMPARE(disk.size(), 512);
        QVERIFY(std::memcmp(disk.constData(), charset.data(), 512U) == 0);
    }

    // 2. PRG (2-byte LE address 0x2000 + 512 bytes = 514 bytes).
    {
        const QString base_path = temp_dir.filePath(QStringLiteral("ecm.prg"));
        QVERIFY(state.exportPRG(base_path, export_properties).isOk());
        const QByteArray disk = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm-charset.prg")));
        QCOMPARE(disk.size(), 514);
        QCOMPARE(static_cast<uint8_t>(disk.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(disk.at(1)), static_cast<uint8_t>(0x20U));
        QVERIFY(std::memcmp(disk.constData() + 2, charset.data(), 512U) == 0);
    }

    // 3. ASM (32 .byte lines of 16 bytes = 512 bytes).
    {
        const QString base_path = temp_dir.filePath(QStringLiteral("ecm.s"));
        QVERIFY(state.exportAsm(base_path, export_properties).isOk());
        const QString asm_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm-charset.s"))));
        QVERIFY(asm_text.contains(QStringLiteral("; Total bytes: 512")));
        QVERIFY(asm_text.contains(QStringLiteral("CHARSET_COUNT = 512")));

        int byte_line_count = 0;
        int decoded_byte_count = 0;
        for (const QString& line : asm_text.split(QLatin1Char('\n'))) {
            if (line.startsWith(QStringLiteral(".byte "))) {
                ++byte_line_count;
                const QString hex_part = line.section(QLatin1Char('\t'), 0, 0).mid(6);
                decoded_byte_count += static_cast<int>(hex_part.split(QLatin1Char(',')).size());
            }
        }
        QCOMPARE(byte_line_count, 32);
        QCOMPARE(decoded_byte_count, 512);
    }

    // 4. C (const uint8_t charset[512] + strict ISO C17 syntax check when compiler present).
    {
        const QString base_path = temp_dir.filePath(QStringLiteral("ecm.c"));
        QVERIFY(state.exportC(base_path, export_properties).isOk());
        const QString c_file_path = temp_dir.filePath(QStringLiteral("ecm-charset.c"));
        const QString c_text = QString::fromUtf8(ReadWholeFile(c_file_path));
        QVERIFY(c_text.contains(QStringLiteral("#define CHARSET_COUNT 512\n")));
        QVERIFY(c_text.contains(QStringLiteral("const uint8_t charset[512] = {")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_file_path);
    }

    // 5. Map & Colors exports remain full size (mapSize + 256 tile colors) in ECM.
    {
        State::ExportProperties map_and_color_properties = export_properties;
        map_and_color_properties.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_COLORS;
        const QString base_path = temp_dir.filePath(QStringLiteral("ecm_mc.raw"));
        QVERIFY(state.exportRaw(base_path, map_and_color_properties).isOk());
        const QByteArray map_raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_mc-map.raw")));
        const QByteArray colors_raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_mc-colors.raw")));
        QCOMPARE(map_raw.size(), static_cast<qsizetype>(state.map().size()));
        QCOMPARE(colors_raw.size(), State::kLegacyTileColorsCount);
    }

    // 6. Optional full 256-char (2,048-byte) ECM export for split-screen programs across RAW/PRG/ASM/C and Quick Export.
    {
        State::ExportProperties full_properties = export_properties;
        full_properties.features = State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_ECM_FULL_CHARSET;
        QCOMPARE(state.exportCharsetByteCount(full_properties), static_cast<size_t>(State::CHAR_BUFFER_SIZE));

        const QString raw_base = temp_dir.filePath(QStringLiteral("ecm_full.raw"));
        QVERIFY(state.exportRaw(raw_base, full_properties).isOk());
        const QByteArray raw_disk = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_full-charset.raw")));
        QCOMPARE(raw_disk.size(), 2048);
        QVERIFY(std::memcmp(raw_disk.constData(), charset.data(), 2048U) == 0);

        const QString prg_base = temp_dir.filePath(QStringLiteral("ecm_full.prg"));
        QVERIFY(state.exportPRG(prg_base, full_properties).isOk());
        const QByteArray prg_disk = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_full-charset.prg")));
        QCOMPARE(prg_disk.size(), 2050);
        QVERIFY(std::memcmp(prg_disk.constData() + 2, charset.data(), 2048U) == 0);

        const QString asm_base = temp_dir.filePath(QStringLiteral("ecm_full.s"));
        QVERIFY(state.exportAsm(asm_base, full_properties).isOk());
        const QString asm_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_full-charset.s"))));
        QVERIFY(asm_text.contains(QStringLiteral("; Total bytes: 2048")));
        QVERIFY(asm_text.contains(QStringLiteral("CHARSET_COUNT = 2048")));
        QVERIFY(asm_text.contains(QStringLiteral("$ee,$ee,$ee,$ee")));

        const QString c_base = temp_dir.filePath(QStringLiteral("ecm_full.c"));
        QVERIFY(state.exportC(c_base, full_properties).isOk());
        const QString c_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_full-charset.c"))));
        QVERIFY(c_text.contains(QStringLiteral("#define CHARSET_COUNT 2048\n")));
        QVERIFY(c_text.contains(QStringLiteral("const uint8_t charset[2048] = {")));

        // Verify Quick Export (`export_()`) honors persisted `EXPORT_FEATURE_ECM_FULL_CHARSET`.
        full_properties.format = State::EXPORT_FORMAT_RAW;
        state.setExportPropertiesDirect(full_properties);
        QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
        const QString quick_base = temp_dir.filePath(QStringLiteral("ecm_quick.raw"));
        QVERIFY(state.exportRaw(quick_base, full_properties).isOk());
        QVERIFY(QFile::remove(temp_dir.filePath(QStringLiteral("ecm_quick-charset.raw"))));
        QVERIFY(state.export_().isOk());
        const QByteArray quick_disk = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_quick-charset.raw")));
        QCOMPARE(quick_disk.size(), 2048);
        QCOMPARE(static_cast<uint8_t>(quick_disk.at(2047)), static_cast<uint8_t>(0xEEU));
    }
}

void TestStateExport::testSaveRawExactBytes()
{
    std::array<uint8_t, 2048> input { };
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<uint8_t>((i * 73U) & 0xFFU);
    }

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("charset.raw"));

    const vchar64::Result<qint64> save_result = StateExport::saveRaw(path, input.data(), input.size());
    QVERIFY(save_result.isOk());
    QCOMPARE(save_result.value(), 2048LL);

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

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("chars.prg"));

    const vchar64::Result<qint64> save_result = StateExport::savePRG(path, payload.data(), payload.size(), 0xC801U);
    QVERIFY(save_result.isOk());
    QCOMPARE(save_result.value(), 258LL);

    const QByteArray disk = ReadWholeFile(path);
    QCOMPARE(disk.size(), static_cast<qsizetype>(258));
    QCOMPARE(static_cast<uint8_t>(disk[0]), static_cast<uint8_t>(0x01U));
    QCOMPARE(static_cast<uint8_t>(disk[1]), static_cast<uint8_t>(0xC8U));
    QVERIFY(std::memcmp(disk.constData() + 2, payload.data(), payload.size()) == 0);

    State loaded;
    quint16 out_address = 0;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadPRG(loaded, path, &out_address);
    QVERIFY(load_result.isOk());
    QCOMPARE(out_address, static_cast<quint16>(0xC801U));
    QVERIFY(std::memcmp(loaded.charset().data(), payload.data(), payload.size()) == 0);
}

void TestStateExport::testSaveAsmFormatAndCoreAppVersion()
{
    const QString previous_version = QCoreApplication::applicationVersion();
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));

    std::array<uint8_t, 17> sample_bytes { };
    for (size_t i = 0; i < 16U; ++i) {
        sample_bytes[i] = static_cast<uint8_t>(i);
    }
    sample_bytes[16] = 0xFEU;

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("hero.s"));

    const vchar64::Result<qint64> save_result = StateExport::saveAsm(
        path,
        sample_bytes.data(),
        sample_bytes.size(),
        QStringLiteral("hero_chars"));
    QVERIFY(save_result.isOk());

    const QString text = QString::fromUtf8(ReadWholeFile(path));
    QVERIFY(text.contains(QStringLiteral("; Exported using VChar64 v1.0.0")));
    QVERIFY(text.contains(QStringLiteral("hero_chars\n")));
    QVERIFY(text.contains(QStringLiteral(".byte $00,$01,$02,$03,$04,$05,$06,$07,$08,$09,$0a,$0b,$0c,$0d,$0e,$0f")));
    QVERIFY(text.contains(QStringLiteral(".byte $fe\t; 16")));
    QVERIFY(text.contains(QStringLiteral("HERO_CHARS_COUNT = 17")));

    QCoreApplication::setApplicationVersion(previous_version);
}

void TestStateExport::testSaveAsmLabelSanitization()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    static constexpr std::array<uint8_t, 4> kSampleBytes = { 0x11U, 0x22U, 0x33U, 0x44U };
    static constexpr std::array<uint16_t, 2> kSampleWords = { 0x0102U, 0x0304U };

    // 1. saveAsm sanitizes leading digits, punctuation, and injected newlines.
    const QString asm_path = temp_dir.filePath(QStringLiteral("sanitized.s"));
    QVERIFY(StateExport::saveAsm(asm_path, kSampleBytes.data(), kSampleBytes.size(), QStringLiteral("64.level-1")).isOk());
    const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
    QVERIFY(asm_text.contains(QStringLiteral("_64_level_1\n")));
    QVERIFY(asm_text.contains(QStringLiteral("_64_LEVEL_1_COUNT = 4\n")));

    // 2. Empty label falls back to vchar64_data, and newline injection cannot break out of label line.
    const QString injected_path = temp_dir.filePath(QStringLiteral("injected.s"));
    QVERIFY(StateExport::saveAsm16(
        injected_path,
        kSampleWords.data(),
        kSampleWords.size(),
        QStringLiteral("tiles\n.org $1000"))
            .isOk());
    const QString injected_text = QString::fromUtf8(ReadWholeFile(injected_path));
    QVERIFY(injected_text.contains(QStringLiteral("tiles__org__1000\n")));
    QVERIFY(!injected_text.contains(QStringLiteral("\n.org $1000")));

    // 3. saveTilesAsm also sanitizes the label while preserving per-tile name comments.
    const QString tiles_asm_path = temp_dir.filePath(QStringLiteral("named_tiles.s"));
    QVERIFY(StateExport::saveTilesAsm(
        tiles_asm_path,
        kSampleBytes.data(),
        kSampleBytes.size(),
        2U,
        { QStringLiteral("Hero"), QString() },
        QStringLiteral("99-tiles"))
            .isOk());
    const QString tiles_asm_text = QString::fromUtf8(ReadWholeFile(tiles_asm_path));
    QVERIFY(tiles_asm_text.contains(QStringLiteral("_99_tiles\n")));
    QVERIFY(tiles_asm_text.contains(QStringLiteral("_99_TILES_COUNT = 4\n")));
    QVERIFY(tiles_asm_text.contains(QStringLiteral("; Tile 0: Hero\n")));
}

void TestStateExport::testSaveCEmptyBufferRejected()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath(QStringLiteral("should_not_exist.c"));
    const vchar64::Result<qint64> save_result = StateExport::saveC(path, nullptr, 0U, QStringLiteral("empty"));
    QVERIFY(!save_result.isOk());
    QCOMPARE(save_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!QFileInfo::exists(path));
}

void TestStateExport::testSaveCBoundarySizesAndIdentifierSanitization()
{
    QCOMPARE(StateExport::sanitizeCIdentifier(QStringLiteral("64.level-1")), QStringLiteral("_64_level_1"));
    QCOMPARE(StateExport::sanitizeCIdentifier(QString { }), QStringLiteral("vchar64_data"));
    QCOMPARE(StateExport::sanitizeCIdentifier(QStringLiteral("charset$main")), QStringLiteral("charset_main"));

    static constexpr std::array<size_t, 5> kSizes = { 1U, 16U, 17U, 33U, 2048U };
    const std::array<std::pair<QString, QString>, 3> label_cases = { {
        { QStringLiteral("64.level-1"), QStringLiteral("_64_level_1") },
        { QString { }, QStringLiteral("vchar64_data") },
        { QStringLiteral("charset$main"), QStringLiteral("charset_main") },
    } };

    const QString c_compiler = FindC17Compiler();
    const QRegularExpression hex_token_regex(QStringLiteral("^0x([0-9a-f]{2})$"));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    QStringList generated_c_paths;

    int case_counter = 0;
    for (const size_t byte_count : kSizes) {
        std::vector<uint8_t> data(byte_count, 0U);
        for (size_t i = 0; i < byte_count; ++i) {
            // Exercise high bytes 0x80..0xFF to catch signed char narrowing bugs.
            data[i] = static_cast<uint8_t>(0x80U | ((i * 37U + 5U) & 0x7FU));
        }

        for (const auto& [raw_label, expected_identifier] : label_cases) {
            const QString file_path = temp_dir.filePath(
                QStringLiteral("export_%1_%2.c").arg(byte_count).arg(case_counter++));

            const vchar64::Result<qint64> save_result = StateExport::saveC(
                file_path,
                data.data(),
                data.size(),
                raw_label);
            QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

            const QString c_text = QString::fromUtf8(ReadWholeFile(file_path));
            QVERIFY(c_text.contains(QStringLiteral("#include <stdint.h>\n")));
            QVERIFY(!c_text.contains(QStringLiteral("const char")));
            QVERIFY(!c_text.contains(QStringLiteral("[][16]")));

            const QString expected_define = QStringLiteral("#define %1_COUNT %2\n")
                                                .arg(expected_identifier.toUpper())
                                                .arg(byte_count);
            const QString expected_declaration = QStringLiteral("const uint8_t %1[%2] = {")
                                                     .arg(expected_identifier)
                                                     .arg(byte_count);
            QVERIFY2(c_text.contains(expected_define), qPrintable(c_text));
            QVERIFY2(c_text.contains(expected_declaration), qPrintable(c_text));

            // Unconditional in-process C initializer grammar & comma-boundary verification.
            const qsizetype open_brace = c_text.indexOf(QLatin1Char('{'));
            const qsizetype close_brace = c_text.lastIndexOf(QStringLiteral("};"));
            QVERIFY(open_brace > 0 && close_brace > open_brace);

            const QString initializer_body = c_text.mid(open_brace + 1, close_brace - open_brace - 1).trimmed();
            QVERIFY(!initializer_body.endsWith(QLatin1Char(',')));

            const QStringList raw_tokens = initializer_body.split(QLatin1Char(','));
            QCOMPARE(raw_tokens.size(), static_cast<qsizetype>(byte_count));

            for (size_t i = 0; i < byte_count; ++i) {
                const QString token = raw_tokens.at(static_cast<qsizetype>(i)).trimmed();
                const QRegularExpressionMatch match = hex_token_regex.match(token);
                QVERIFY2(
                    match.hasMatch(),
                    qPrintable(QStringLiteral("Malformed C hex token '%1' at index %2 (N=%3)")
                            .arg(token)
                            .arg(i)
                            .arg(byte_count)));
                bool ok = false;
                const uint parsed = match.captured(1).toUInt(&ok, 16);
                QVERIFY(ok);
                QCOMPARE(static_cast<uint8_t>(parsed), data[i]);
            }

            generated_c_paths.append(file_path);
        }
    }

    // Batch strict ISO C17 syntax verification across all generated files in one invocation.
    VerifyC17SyntaxWithHostCompiler(c_compiler, generated_c_paths);
}

void TestStateExport::testQuickExportDispatchesExportFormatC()
{
    State state;
    state.resetCharsetBuffer();

    State::ExportProperties export_properties { };
    export_properties.addresses[0] = 0x2000U;
    export_properties.addresses[1] = 0x2800U;
    export_properties.addresses[2] = 0xD800U;
    export_properties.format = State::EXPORT_FORMAT_C;
    export_properties.features = State::EXPORT_FEATURE_ALL;

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString base_file = temp_dir.filePath(QStringLiteral("game.c"));

    QVERIFY(state.exportC(base_file, export_properties).isOk());

    // Mutate charset byte 0 from 0x00 -> 0x7E and invoke quick-export State::export_() (Ctrl+E path).
    State::CharsetBuffer mutated = state.charset();
    mutated[0] = 0x7EU;
    state.setCharsetBytes(mutated.data(), mutated.size());

    const vchar64::Result<void> quick_result = state.export_();
    QVERIFY2(quick_result.isOk(), qPrintable(quick_result.isOk() ? QString() : quick_result.error().detail));

    const std::array<QString, 3> generated_files = {
        temp_dir.filePath(QStringLiteral("game-charset.c")),
        temp_dir.filePath(QStringLiteral("game-map.c")),
        temp_dir.filePath(QStringLiteral("game-colors.c")),
    };

    for (const QString& c_file : generated_files) {
        QVERIFY2(QFileInfo::exists(c_file), qPrintable(c_file));
        const QString content = QString::fromUtf8(ReadWholeFile(c_file));
        QVERIFY(content.contains(QStringLiteral("#include <stdint.h>")));
        QVERIFY(content.contains(QStringLiteral("const uint8_t ")));
        QVERIFY(!content.contains(QStringLiteral(".byte $")));
    }

    const QString charset_c = QString::fromUtf8(ReadWholeFile(generated_files[0]));
    QVERIFY(charset_c.contains(QStringLiteral("0x7e")));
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

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto expected_bytes = [](const State::MapBuffer& map_buffer) {
        QByteArray result;
        result.reserve(static_cast<qsizetype>(map_buffer.size()));
        for (const uint16_t cell : map_buffer) {
            result.append(static_cast<char>(cell & 0xFFU));
        }
        return result;
    };

    // 1. "All maps" mode (EXPORT_FEATURE_ALL, bit 4 clear).
    {
        State::ExportProperties export_properties { };
        export_properties.addresses[0] = 0x3800U;
        export_properties.addresses[1] = 0x4400U;
        export_properties.addresses[2] = 0xD800U;
        export_properties.features = State::EXPORT_FEATURE_ALL;

        // RAW.
        export_properties.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("game.raw")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-charset.raw"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-colors.raw"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-map.raw"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = temp_dir.filePath(QStringLiteral("game-map0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(path));
            QCOMPARE(ReadWholeFile(path), expected_bytes(state.mapAt(i)));
        }

        // PRG.
        export_properties.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(temp_dir.filePath(QStringLiteral("game.prg")), export_properties).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-map.prg"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = temp_dir.filePath(QStringLiteral("game-map0%1.prg").arg(i + 1));
            const QByteArray raw = ReadWholeFile(path);
            QCOMPARE(raw.size(), static_cast<qsizetype>(8));
            QCOMPARE(static_cast<uint8_t>(raw.at(0)), static_cast<uint8_t>(0x00U));
            QCOMPARE(static_cast<uint8_t>(raw.at(1)), static_cast<uint8_t>(0x44U));
            QCOMPARE(raw.mid(2), expected_bytes(state.mapAt(i)));
        }

        // ASM.
        export_properties.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(temp_dir.filePath(QStringLiteral("game.s")), export_properties).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-map.s"))));
        for (int i = 0; i < 3; ++i) {
            const QString path = temp_dir.filePath(QStringLiteral("game-map0%1.s").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(path));
            QVERIFY(text.contains(QStringLiteral("map0%1\n").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("MAP0%1_COUNT = 6").arg(i + 1)));
        }

        // C (including strict C17 syntax verification when host compiler is present).
        export_properties.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(temp_dir.filePath(QStringLiteral("game.c")), export_properties).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("game-map.c"))));
        const QString compiler = FindC17Compiler();
        QStringList map_c_paths;
        for (int i = 0; i < 3; ++i) {
            const QString path = temp_dir.filePath(QStringLiteral("game-map0%1.c").arg(i + 1));
            const QString text = QString::fromUtf8(ReadWholeFile(path));
            QVERIFY(text.contains(QStringLiteral("const uint8_t map0%1[6]").arg(i + 1)));
            QVERIFY(text.contains(QStringLiteral("#define MAP0%1_COUNT 6").arg(i + 1)));
            map_c_paths.append(path);
        }
        VerifyC17SyntaxWithHostCompiler(compiler, map_c_paths);
    }

    // 2. "Current map only" mode (EXPORT_FEATURE_MAP | EXPORT_FEATURE_CURRENT_MAP_ONLY, active mapIndex = 1).
    {
        State::ExportProperties export_properties { };
        export_properties.addresses[1] = 0x4400U;
        export_properties.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;

        // RAW.
        export_properties.format = State::EXPORT_FORMAT_RAW;
        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("cur.raw")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map.raw"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map01.raw"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-map.raw"))), expected_bytes(state.mapAt(1)));

        // PRG.
        export_properties.format = State::EXPORT_FORMAT_PRG;
        QVERIFY(state.exportPRG(temp_dir.filePath(QStringLiteral("cur.prg")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map.prg"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map01.prg"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-map.prg"))).mid(2), expected_bytes(state.mapAt(1)));

        // ASM.
        export_properties.format = State::EXPORT_FORMAT_ASM;
        QVERIFY(state.exportAsm(temp_dir.filePath(QStringLiteral("cur.s")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map.s"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map01.s"))));
        const QString asm_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-map.s"))));
        QVERIFY(asm_text.contains(QStringLiteral("map\n")));
        QVERIFY(asm_text.contains(QStringLiteral("MAP_COUNT = 6")));

        // C.
        export_properties.format = State::EXPORT_FORMAT_C;
        QVERIFY(state.exportC(temp_dir.filePath(QStringLiteral("cur.c")), export_properties).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map.c"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cur-map01.c"))));
        const QString c_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("cur-map.c"))));
        QVERIFY(c_text.contains(QStringLiteral("const uint8_t map[6]")));
        QVERIFY(c_text.contains(QStringLiteral("#define MAP_COUNT 6")));
    }

    // 3. Quick Export (State::export_()) persistence.
    {
        State::ExportProperties export_properties { };
        export_properties.format = State::EXPORT_FORMAT_RAW;
        export_properties.features = State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_CURRENT_MAP_ONLY;
        state.setExportPropertiesDirect(export_properties);

        const QString quick_base = temp_dir.filePath(QStringLiteral("quick.raw"));
        QVERIFY(state.exportRaw(quick_base, export_properties).isOk());
        QVERIFY(QFile::remove(temp_dir.filePath(QStringLiteral("quick-map.raw"))));

        state.setMapIndex(2);
        QVERIFY(state.export_().isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("quick-map.raw"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("quick-map01.raw"))));
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("quick-map.raw"))), expected_bytes(state.mapAt(2)));

        // Clear EXPORT_FEATURE_CURRENT_MAP_ONLY and verify export_() writes all 3 maps.
        export_properties.features = State::EXPORT_FEATURE_MAP;
        state.setExportPropertiesDirect(export_properties);
        QVERIFY(state.export_().isOk());
        for (int i = 0; i < 3; ++i) {
            const QString path = temp_dir.filePath(QStringLiteral("quick-map0%1.raw").arg(i + 1));
            QVERIFY(QFileInfo::exists(path));
            QCOMPARE(ReadWholeFile(path), expected_bytes(state.mapAt(i)));
        }
    }
}

void TestStateExport::testQSaveFileFailurePropagationRootSafe()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Create a regular file "not_a_directory" so "not_a_directory/impossible.out" fails deterministically even as root.
    const QString blocker_path = temp_dir.filePath(QStringLiteral("not_a_directory"));
    {
        QFile blocker(blocker_path);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        QCOMPARE(blocker.write("x", 1), 1LL);
    }

    const QString impossible_target = blocker_path + QStringLiteral("/impossible.out");
    static constexpr std::array<uint8_t, 16> kSampleBytes = { 1U, 2U, 3U, 4U };
    QImage valid_image(8, 8, QImage::Format_ARGB32);
    valid_image.fill(0xFFFFFFFFU);

    State dirty_state;
    dirty_state.tileInvert(0); // Make dirty_state.isModified() == true.
    QVERIFY(dirty_state.isModified());

    const vchar64::Result<qint64> vchar_result = StateExport::saveVChar64(dirty_state, impossible_target);
    QVERIFY(!vchar_result.isOk());
    QCOMPARE(vchar_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    const vchar64::Result<qint64> raw_result = StateExport::saveRaw(
        impossible_target,
        kSampleBytes.data(),
        kSampleBytes.size());
    QVERIFY(!raw_result.isOk());
    QCOMPARE(raw_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    const vchar64::Result<qint64> prg_result = StateExport::savePRG(
        impossible_target,
        kSampleBytes.data(),
        kSampleBytes.size(),
        0x2000U);
    QVERIFY(!prg_result.isOk());
    QCOMPARE(prg_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    const vchar64::Result<qint64> asm_result = StateExport::saveAsm(
        impossible_target,
        kSampleBytes.data(),
        kSampleBytes.size(),
        QStringLiteral("lbl"));
    QVERIFY(!asm_result.isOk());
    QCOMPARE(asm_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    const vchar64::Result<qint64> c_result = StateExport::saveC(
        impossible_target,
        kSampleBytes.data(),
        kSampleBytes.size(),
        QStringLiteral("lbl"));
    QVERIFY(!c_result.isOk());
    QCOMPARE(c_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    const vchar64::Result<qint64> png_result = StateExport::savePNG(impossible_target, valid_image);
    QVERIFY(!png_result.isOk());
    QCOMPARE(png_result.error().code, vchar64::ErrorCode::FileOpenFailed);

    State::ExportProperties export_properties { };
    export_properties.features = State::EXPORT_FEATURE_CHARSET;
    export_properties.format = State::EXPORT_FORMAT_RAW;
    QVERIFY(!dirty_state.exportRaw(impossible_target, export_properties).isOk());

    // Failed saveProject must not clear _undoStack->isClean() / isModified().
    const vchar64::Result<void> save_project_result = dirty_state.saveProject(impossible_target);
    QVERIFY(!save_project_result.isOk());
    QVERIFY(dirty_state.isModified());
    QVERIFY(!dirty_state.getUndoStack()->isClean());
}

void TestStateExport::testQSaveFileAtomicityPreservesExistingFileOnAbort()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const QString existing_path = temp_dir.filePath(QStringLiteral("precious_project.vchar64proj"));
    const QByteArray sentinel("EXISTING_USER_PROJECT_KEEP_SAFE!");
    QCOMPARE(sentinel.size(), static_cast<qsizetype>(32));

    {
        QFile seed(existing_path);
        QVERIFY(seed.open(QIODevice::WriteOnly));
        QCOMPARE(seed.write(sentinel), static_cast<qint64>(sentinel.size()));
    }

    static constexpr std::array<uint8_t, 4> kSampleBuffer = { 1U, 2U, 3U, 4U };

    // 1. Pre-open validation failures across StateExport writers must leave existing_path untouched.
    QVERIFY(!StateExport::saveC(existing_path, kSampleBuffer.data(), 0U, QStringLiteral("id")).isOk());
    QCOMPARE(ReadWholeFile(existing_path), sentinel);

    QVERIFY(!StateExport::savePNG(existing_path, QImage { }).isOk());
    QCOMPARE(ReadWholeFile(existing_path), sentinel);

    QVERIFY(!StateExport::saveRaw(existing_path, nullptr, 16U).isOk());
    QCOMPARE(ReadWholeFile(existing_path), sentinel);

    QVERIFY(!StateExport::saveTilesAsm(existing_path, kSampleBuffer.data(), kSampleBuffer.size(), 0U, { }, QStringLiteral("tiles")).isOk());
    QCOMPARE(ReadWholeFile(existing_path), sentinel);

    const vchar64::FontKerningTable disabled_kerning;
    QVERIFY(!StateExport::saveKerningRaw(existing_path, disabled_kerning, 1, 1).isOk());
    QCOMPARE(ReadWholeFile(existing_path), sentinel);

#ifdef Q_OS_UNIX
    // 2. When the target file itself is writable (0644) inside a read-only directory (0555),
    //    naive QFile(WriteOnly|Truncate) would clobber the file whereas atomic QSaveFile fails
    //    creating its sibling temp file and preserves the original contents intact.
    if (::geteuid() != 0) {
        const QString locked_dir = temp_dir.filePath(QStringLiteral("readonly_parent"));
        QVERIFY(QDir().mkdir(locked_dir));
        const QString locked_target = QDir(locked_dir).filePath(QStringLiteral("existing.vchar64proj"));
        {
            QFile seed(locked_target);
            QVERIFY(seed.open(QIODevice::WriteOnly));
            QCOMPARE(seed.write(sentinel), static_cast<qint64>(sentinel.size()));
        }

        const QByteArray native_locked_dir = QFile::encodeName(locked_dir);
        const QByteArray native_locked_target = QFile::encodeName(locked_target);
        QCOMPARE(::chmod(native_locked_target.constData(), 0644), 0);
        QCOMPARE(::chmod(native_locked_dir.constData(), 0555), 0);

        struct RestoreDirPermissions {
            QByteArray dir_path;
            ~RestoreDirPermissions()
            {
                ::chmod(dir_path.constData(), 0755);
            }
        } restore_guard { native_locked_dir };

        const State state;
        const vchar64::Result<qint64> save_project_result = StateExport::saveVChar64(state, locked_target);
        QVERIFY(!save_project_result.isOk());
        QCOMPARE(save_project_result.error().code, vchar64::ErrorCode::FileOpenFailed);
        QCOMPARE(ReadWholeFile(locked_target), sentinel);

        const vchar64::Result<qint64> save_raw_result = StateExport::saveRaw(
            locked_target,
            kSampleBuffer.data(),
            kSampleBuffer.size());
        QVERIFY(!save_raw_result.isOk());
        QCOMPARE(save_raw_result.error().code, vchar64::ErrorCode::FileOpenFailed);
        QCOMPARE(ReadWholeFile(locked_target), sentinel);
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
    State arbitrary_state;
    QVERIFY(arbitrary_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
    for (int tile_index = 0; tile_index < 300; ++tile_index) {
        arbitrary_state.setTileColorDirect(tile_index, static_cast<uint8_t>((tile_index + 3) & 0x0F));
    }

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString base = temp_dir.filePath(QStringLiteral("arb300.bin"));

    State::ExportProperties export_properties { };
    export_properties.features = State::EXPORT_FEATURE_COLORS;
    export_properties.addresses[2] = 0xD800U;

    QVERIFY(arbitrary_state.exportRaw(base, export_properties).isOk());
    const QByteArray raw_colors = ReadWholeFile(temp_dir.filePath(QStringLiteral("arb300-colors.bin")));
    QCOMPARE(raw_colors.size(), static_cast<qsizetype>(300));
    QCOMPARE(static_cast<uint8_t>(raw_colors.at(299)), static_cast<uint8_t>((299 + 3) & 0x0F));

    QVERIFY(arbitrary_state.exportPRG(base, export_properties).isOk());
    const QByteArray prg_colors = ReadWholeFile(temp_dir.filePath(QStringLiteral("arb300-colors.bin")));
    QCOMPARE(prg_colors.size(), static_cast<qsizetype>(302));
    QCOMPARE(static_cast<uint8_t>(prg_colors.at(0)), static_cast<uint8_t>(0x00U));
    QCOMPARE(static_cast<uint8_t>(prg_colors.at(1)), static_cast<uint8_t>(0xD8U));

    QVERIFY(arbitrary_state.exportAsm(base, export_properties).isOk());
    const QString asm_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("arb300-colors.bin"))));
    QVERIFY(asm_text.contains(QStringLiteral("COLORS_COUNT = 300\n")));

    const QString c_path = temp_dir.filePath(QStringLiteral("arb300_c.c"));
    QVERIFY(arbitrary_state.exportC(c_path, export_properties).isOk());
    const QString c_text = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("arb300_c-colors.c"))));
    QVERIFY(c_text.contains(QStringLiteral("#define COLORS_COUNT 300\n")));
    QVERIFY(c_text.contains(QStringLiteral("const uint8_t colors[300] = {")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("arb300_c-colors.c")));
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

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 2. Formulaic synthesis (2x2, interleaved=64 -> 64 * 4 = 256 bytes).
    {
        State formula_state;
        QVERIFY(formula_state.setTilePropertiesDirect({ QSize(2, 2), 64 }));
        State::ExportProperties export_properties { };
        export_properties.features = State::EXPORT_FEATURE_TILES;
        const QString path = temp_dir.filePath(QStringLiteral("formula.bin"));
        QVERIFY(formula_state.exportRaw(path, export_properties).isOk());
        const QByteArray raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("formula-tiles.bin")));
        QCOMPARE(raw.size(), static_cast<qsizetype>(256));
        // Tile 3: chars { 3, 67, 131, 195 }.
        QCOMPARE(static_cast<uint8_t>(raw.at(12)), static_cast<uint8_t>(3U));
        QCOMPARE(static_cast<uint8_t>(raw.at(13)), static_cast<uint8_t>(67U));
        QCOMPARE(static_cast<uint8_t>(raw.at(14)), static_cast<uint8_t>(131U));
        QCOMPARE(static_cast<uint8_t>(raw.at(15)), static_cast<uint8_t>(195U));
    }

    // 3. Arbitrary 300 2x2 tiles -> 1,200 bytes across RAW, PRG ($4800), ASM, and C17.
    {
        State arbitrary_state;
        QVERIFY(arbitrary_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        for (int tile_index = 0; tile_index < 300; ++tile_index) {
            arbitrary_state.setTileCharIndex(tile_index, 0, 0, (tile_index * 3 + 1) & 0xFF, false);
            arbitrary_state.setTileCharIndex(tile_index, 1, 0, (tile_index * 3 + 2) & 0xFF, false);
            arbitrary_state.setTileCharIndex(tile_index, 0, 1, (tile_index * 3 + 3) & 0xFF, false);
            arbitrary_state.setTileCharIndex(tile_index, 1, 1, (tile_index * 3 + 4) & 0xFF, false);
        }

        State::ExportProperties export_properties { };
        export_properties.features = State::EXPORT_FEATURE_TILES;
        export_properties.addresses[3] = 0x4800U;

        const QString raw_base = temp_dir.filePath(QStringLiteral("arb.raw"));
        QVERIFY(arbitrary_state.exportRaw(raw_base, export_properties).isOk());
        const QByteArray raw_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("arb-tiles.raw")));
        QCOMPARE(raw_tiles.size(), static_cast<qsizetype>(1200));
        QByteArray expected_raw_tiles(1200, '\0');
        for (int i = 0; i < 1200; ++i) {
            expected_raw_tiles[i] = static_cast<char>(arbitrary_state.tileTable()[static_cast<size_t>(i)] & 0xFFU);
        }
        QCOMPARE(raw_tiles, expected_raw_tiles);

        const QString prg_base = temp_dir.filePath(QStringLiteral("arb.prg"));
        QVERIFY(arbitrary_state.exportPRG(prg_base, export_properties).isOk());
        const QByteArray prg_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("arb-tiles.prg")));
        QCOMPARE(prg_tiles.size(), static_cast<qsizetype>(1202));
        QCOMPARE(static_cast<uint8_t>(prg_tiles.at(0)), static_cast<uint8_t>(0x00U));
        QCOMPARE(static_cast<uint8_t>(prg_tiles.at(1)), static_cast<uint8_t>(0x48U));

        const QString asm_base = temp_dir.filePath(QStringLiteral("arb.s"));
        QVERIFY(arbitrary_state.exportAsm(asm_base, export_properties).isOk());
        const QString asm_tiles = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("arb-tiles.s"))));
        QVERIFY(asm_tiles.contains(QStringLiteral("tiles\n")));
        QVERIFY(asm_tiles.contains(QStringLiteral("TILES_COUNT = 1200\n")));

        const QString c_base = temp_dir.filePath(QStringLiteral("arb.c"));
        QVERIFY(arbitrary_state.exportC(c_base, export_properties).isOk());
        const QString c_tiles_path = temp_dir.filePath(QStringLiteral("arb-tiles.c"));
        const QString c_tiles = QString::fromUtf8(ReadWholeFile(c_tiles_path));
        QVERIFY(c_tiles.contains(QStringLiteral("#define TILES_COUNT 1200\n")));
        QVERIFY(c_tiles.contains(QStringLiteral("const uint8_t tiles[1200] = {")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_tiles_path);
    }
}

void TestStateExport::testMapExportWidthAuto8BitAnd16BitLe()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. <= 256 tiles with kAuto -> 8-bit map export.
    {
        State state_256;
        QVERIFY(state_256.replaceMap(QSize(3, 1), State::MapBuffer { 1U, 2U, 255U }));
        State::ExportProperties export_properties { };
        export_properties.features = State::EXPORT_FEATURE_MAP;
        export_properties.mapWidth = State::MapExportWidth::kAuto;

        QVERIFY(state_256.exportRaw(temp_dir.filePath(QStringLiteral("m256.raw")), export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("m256-map.raw"))), QByteArray::fromHex("0102ff"));

        QVERIFY(state_256.exportAsm(temp_dir.filePath(QStringLiteral("m256.s")), export_properties).isOk());
        const QString asm_256 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("m256-map.s"))));
        QVERIFY(asm_256.contains(QStringLiteral(".byte ")));
        QVERIFY(!asm_256.contains(QStringLiteral(".word ")));

        QVERIFY(state_256.exportC(temp_dir.filePath(QStringLiteral("m256.c")), export_properties).isOk());
        const QString c_256 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("m256-map.c"))));
        QVERIFY(c_256.contains(QStringLiteral("const uint8_t map[3] = {")));
    }

    // 2. > 256 tiles (1,024 tiles) with kAuto -> 16-bit LE map export, plus explicit k16Bit on <= 256 tiles.
    {
        State state_1024;
        QVERIFY(state_1024.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1024 }));
        QVERIFY(state_1024.replaceMap(QSize(3, 1), State::MapBuffer { 0x0001U, 0x012BU, 0x03FFU }));

        State::ExportProperties export_properties { };
        export_properties.features = State::EXPORT_FEATURE_MAP;
        export_properties.addresses[1] = 0x4200U;
        export_properties.mapWidth = State::MapExportWidth::kAuto;

        QVERIFY(state_1024.exportRaw(temp_dir.filePath(QStringLiteral("m1024.raw")), export_properties).isOk());
        QCOMPARE(
            ReadWholeFile(temp_dir.filePath(QStringLiteral("m1024-map.raw"))),
            QByteArray::fromHex("01002b01ff03"));

        QVERIFY(state_1024.exportPRG(temp_dir.filePath(QStringLiteral("m1024.prg")), export_properties).isOk());
        QCOMPARE(
            ReadWholeFile(temp_dir.filePath(QStringLiteral("m1024-map.prg"))),
            QByteArray::fromHex("004201002b01ff03"));

        QVERIFY(state_1024.exportAsm(temp_dir.filePath(QStringLiteral("m1024.s")), export_properties).isOk());
        const QString asm_1024 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("m1024-map.s"))));
        QVERIFY(asm_1024.contains(QStringLiteral(".word $0001,$012b,$03ff")));
        QVERIFY(asm_1024.contains(QStringLiteral("MAP_COUNT = 3\n")));

        const QString c_1024_path = temp_dir.filePath(QStringLiteral("m1024-map.c"));
        QVERIFY(state_1024.exportC(temp_dir.filePath(QStringLiteral("m1024.c")), export_properties).isOk());
        const QString c_1024 = QString::fromUtf8(ReadWholeFile(c_1024_path));
        QVERIFY(c_1024.contains(QStringLiteral("#define MAP_COUNT 3\n")));
        QVERIFY(c_1024.contains(QStringLiteral("const uint16_t map[3] = {")));
        QVERIFY(c_1024.contains(QStringLiteral("0x0001, 0x012b, 0x03ff")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_1024_path);

        // Verify 8 words/line wrapping on a 10-cell map.
        QVERIFY(state_1024.replaceMap(QSize(10, 1), State::MapBuffer { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U }));
        QVERIFY(state_1024.exportAsm(temp_dir.filePath(QStringLiteral("wrap10.s")), export_properties).isOk());
        const QString asm_wrap = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("wrap10-map.s"))));
        QCOMPARE(asm_wrap.count(QStringLiteral(".word ")), 2);

        // Explicit k8Bit override emits 1 byte per cell (& 0xFFU) even on > 256 tiles.
        QVERIFY(state_1024.replaceMap(QSize(3, 1), State::MapBuffer { 0x0001U, 0x012BU, 0x03FFU }));
        export_properties.mapWidth = State::MapExportWidth::k8Bit;
        QVERIFY(state_1024.exportRaw(temp_dir.filePath(QStringLiteral("force8.raw")), export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("force8-map.raw"))), QByteArray::fromHex("012bff"));

        // Explicit k16Bit override emits 16-bit LE even on <= 256 tiles.
        State state_small;
        QVERIFY(state_small.replaceMap(QSize(2, 1), State::MapBuffer { 5U, 10U }));
        export_properties.mapWidth = State::MapExportWidth::k16Bit;
        QVERIFY(state_small.exportRaw(temp_dir.filePath(QStringLiteral("force16.raw")), export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("force16-map.raw"))), QByteArray::fromHex("05000a00"));
    }
}

void TestStateExport::testDocumentImageRenderer300TileArbitrary2x2()
{
    const int saved_palette = Palette::activePalette();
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

    for (int tile_index = 0; tile_index < 300; ++tile_index) {
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                state.setTileCharIndex(tile_index, x, y, (tile_index + x + y) % 16, false);
            }
        }
        state.setTileColorDirect(tile_index, static_cast<uint8_t>(tile_index % 16));
    }
    state.setTileCharIndex(299, 0, 0, 5, false);
    state.setTileColorDirect(299, 7U); // Pepto Yellow.

    QVERIFY(state.replaceMap(QSize(2, 1), State::MapBuffer { 0U, 299U }));

    const QImage tileset_image = DocumentImageRenderer::renderTileset(state, false);
    // tile_columns = 32 / 2 = 16; tile_rows = ceil(300 / 16) = 19 -> 256 x 304 px.
    QCOMPARE(tileset_image.size(), QSize(256, 304));
    // Tile 299 is at col = 299 % 16 = 11, row = 299 / 16 = 18 -> pixel (176, 288).
    QCOMPARE(tileset_image.pixelColor(11 * 16, 18 * 16), Palette::getColor(7));

    const QImage map_image = DocumentImageRenderer::renderMap(state, false);
    QCOMPARE(map_image.size(), QSize(32, 16));
    QCOMPARE(map_image.pixelColor(16, 0), Palette::getColor(7));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString png_base = temp_dir.filePath(QStringLiteral("arb300.png"));
    QVERIFY(state.exportPNG(png_base, true, true, false, false).isOk());
    const QImage reloaded_tileset(temp_dir.filePath(QStringLiteral("arb300-charset.png")));
    const QImage reloaded_map(temp_dir.filePath(QStringLiteral("arb300-map.png")));
    QCOMPARE(reloaded_tileset.size(), QSize(256, 304));
    QCOMPARE(reloaded_map.size(), QSize(32, 16));
    QCOMPARE(reloaded_tileset.pixelColor(11 * 16, 18 * 16), Palette::getColor(7));
    QCOMPARE(reloaded_map.pixelColor(16, 0), Palette::getColor(7));

    Palette::setActivePalette(saved_palette);
}

void TestStateExport::testSaveVChar64V6BitmapRoundTripAndV5BackwardsCompat()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Standard Text/ECM project writes canonical v6 with zero optional planes or chunks.
    {
        State text_state;
        text_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        const QString v6_path = temp_dir.filePath(QStringLiteral("plain_ecm_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(text_state, v6_path);
        QVERIFY(save_result.isOk());
        const QByteArray raw = ReadWholeFile(v6_path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)));
        StateImport::VChar64Header header { };
        StateImport::VChar64V5ExtHeader ext_header { };
        std::memcpy(&header, raw.constData(), sizeof(header));
        std::memcpy(&ext_header, raw.constData() + sizeof(header), sizeof(ext_header));
        QCOMPARE(header.version, uint8_t { 6U });
        QCOMPARE(ext_header.reserved[0], uint8_t { 1U });
        QCOMPARE(ext_header.reserved[1], uint8_t { 0U });
        QCOMPARE(qFromLittleEndian<quint16>(&ext_header.reserved[2]), uint16_t { 0x4C00U });
        QCOMPARE(ext_header.reserved[4], uint8_t { 0U });
        QCOMPARE(ext_header.reserved[5], uint8_t { 0U });
        QCOMPARE(ext_header.reserved[6], uint8_t { 0U });
    }

    // 2. Bitmap_HR Formulaic 1,000-char round-trip (v6, 16-bit map cells, Screen RAM colors).
    {
        State source_state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1000);
        charset[999U * 8U + 7U] = 0x5AU;
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(1000);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(1000);
        tile_screen_colors[999] = 0xE3U;
        State::MapBuffer map(40U * 25U, uint16_t { 0U });
        map[999] = 999U;
        State::ScreenColorMapBuffer screen_map(40U * 25U, uint8_t { 0x10U });
        screen_map[999] = 0xA6U;

        QVERIFY(source_state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(40, 25),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            tile_screen_colors,
            { screen_map }));
        source_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        State::ExportProperties export_properties = source_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_SCREEN_COLORS);
        export_properties.addresses[4] = 0x5200U;
        source_state.setExportPropertiesDirect(export_properties);

        const QString v6_path = temp_dir.filePath(QStringLiteral("bitmap_hr_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, v6_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));
        const QByteArray raw = ReadWholeFile(v6_path);
        QCOMPARE(static_cast<qint64>(raw.size()), save_result.value());
        QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 6U });

        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, v6_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(loaded_state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(loaded_state.activeCharCount(), 1000);
        QCOMPARE(loaded_state.charset()[999U * 8U + 7U], uint8_t { 0x5AU });
        QCOMPARE(loaded_state.getTileIndexFromMap(QPoint(39, 24)), 999);
        QCOMPARE(loaded_state.getScreenColorForTile(999), uint8_t { 0xE3U });
        QCOMPARE(loaded_state.getScreenColorFromMap(0, QPoint(39, 24)), 0xA6);
        QCOMPARE(loaded_state.exportProperties().addresses[4], uint16_t { 0x5200U });
        QCOMPARE(loaded_state.exportProperties().features, export_properties.features);
    }

    // 3. Bitmap_MC Arbitrary 1,200 tiles, 16-bit _tileTable, multi-map round-trip.
    {
        State source_state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1200);
        charset[1199U * 8U] = 0xE4U;
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(1200);
        tile_colors[1199] = 15U;
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(1200);
        tile_screen_colors[1199] = 0x8CU;
        std::vector<uint16_t> tile_table(1200U, uint16_t { 0U });
        for (size_t i = 0U; i < 1200U; ++i) {
            tile_table[i] = static_cast<uint16_t>(1199U - i);
        }
        State::MapBuffer map_0 = { 0U, 1199U };
        State::MapBuffer map_1 = { 1199U, 500U };
        State::ColorMapBuffer color_map_0 = { 14U, 15U };
        State::ColorMapBuffer color_map_1 = { 9U, 10U };
        State::ScreenColorMapBuffer screen_color_map_0 = { 0x12U, 0x34U };
        State::ScreenColorMapBuffer screen_color_map_1 = { 0x56U, 0x78U };

        QVERIFY(source_state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(2, 1),
            { map_0, map_1 },
            { color_map_0, color_map_1 },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1200 },
            tile_table,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            tile_screen_colors,
            { screen_color_map_0, screen_color_map_1 }));

        const QString v6_path = temp_dir.filePath(QStringLiteral("bitmap_mc_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, v6_path);
        QVERIFY(save_result.isOk());

        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, v6_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(loaded_state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(loaded_state.maxTiles(), 1200);
        QCOMPARE(loaded_state.getTileCharIndex(0, 0, 0), 1199);
        QCOMPARE(loaded_state.getTileCharIndex(1199, 0, 0), 0);
        QCOMPARE(loaded_state.tileColors()[1199], uint8_t { 15U });
        QCOMPARE(loaded_state.getScreenColorForTile(1199), uint8_t { 0x8CU });
        QCOMPARE(loaded_state.getMapCount(), 2);
        QCOMPARE(loaded_state.getScreenColorFromMap(1, QPoint(1, 0)), 0x78);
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

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(300);
    charset[299U * 8U] = 0xAAU;
    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(300);
    State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(300);
    tile_screen_colors[0] = 0x21U;
    tile_screen_colors[1] = 0x43U;
    std::vector<uint16_t> tile_table = { 299U, 256U };
    State::MapBuffer map_0 = { 0U, 1U };
    State::MapBuffer map_1 = { 1U, 0U };
    State::ScreenColorMapBuffer screen_color_map_0 = { 0x65U, 0x87U };
    State::ScreenColorMapBuffer screen_color_map_1 = { 0xA9U, 0xCBU };

    QVERIFY(state.assignImportedBuffers(
        charset,
        tile_colors,
        QSize(2, 1),
        { map_0, map_1 },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
        tile_table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        tile_screen_colors,
        { screen_color_map_0, screen_color_map_1 }));
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(300U * 8U));

    // PER_TILE: single -screen-colors (2 bytes), 16-bit -tiles (2 words = 4 bytes), 2,400-byte -charset.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    State::ExportProperties export_properties = state.exportProperties();
    export_properties.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_SCREEN_COLORS);
    export_properties.addresses[0] = 0x2000U;
    export_properties.addresses[3] = 0x4800U;
    export_properties.addresses[4] = 0x4C00U;

    const QString raw_base = temp_dir.filePath(QStringLiteral("bm.bin"));
    QVERIFY(state.exportRaw(raw_base, export_properties).isOk());
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-charset.bin"))).size(), 2400);
    const QByteArray raw_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-tiles.bin")));
    QCOMPARE(raw_tiles.size(), 4);
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(raw_tiles.constData())), quint16 { 299U });
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(raw_tiles.constData() + 2)), quint16 { 256U });
    const QByteArray raw_screen_colors = ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-screen-colors.bin")));
    QCOMPARE(raw_screen_colors, QByteArray("\x21\x43", 2));

    // PER_CHAR multi-map: PRG / ASM / C emit -screen-colors01..02 with load address $4C00.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    const QString prg_base = temp_dir.filePath(QStringLiteral("bm.prg"));
    QVERIFY(state.exportPRG(prg_base, export_properties).isOk());
    const QByteArray prg_screen_colors_2 = ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-screen-colors02.prg")));
    QCOMPARE(prg_screen_colors_2.size(), 4);
    QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_screen_colors_2.constData())), quint16 { 0x4C00U });
    QCOMPARE(static_cast<uint8_t>(prg_screen_colors_2[2]), uint8_t { 0xA9U });
    QCOMPARE(static_cast<uint8_t>(prg_screen_colors_2[3]), uint8_t { 0xCBU });

    const QString asm_base = temp_dir.filePath(QStringLiteral("bm.s"));
    QVERIFY(state.exportAsm(asm_base, export_properties).isOk());
    const QString asm_tiles = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-tiles.s"))));
    QVERIFY(asm_tiles.contains(QStringLiteral(".word $012b,$0100")));
    const QString asm_screen_colors_1 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-screen-colors01.s"))));
    QVERIFY(asm_screen_colors_1.contains(QStringLiteral("screen_colors01\n")));
    QVERIFY(asm_screen_colors_1.contains(QStringLiteral(".byte $65,$87")));

    const QString c_base = temp_dir.filePath(QStringLiteral("bm.c"));
    QVERIFY(state.exportC(c_base, export_properties).isOk());
    const QString c_tiles = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-tiles.c"))));
    QVERIFY(c_tiles.contains(QStringLiteral("const uint16_t tiles[2]")));
    QVERIFY(c_tiles.contains(QStringLiteral("0x012b")));
    const QString c_screen_colors_2 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("bm-screen-colors02.c"))));
    QVERIFY(c_screen_colors_2.contains(QStringLiteral("const uint8_t screen_colors02[2]")));
    QVERIFY(c_screen_colors_2.contains(QStringLiteral("0xa9, 0xcb")));

    // PNG export in Bitmap mode.
    const QString png_base = temp_dir.filePath(QStringLiteral("bm.png"));
    QVERIFY(state.exportPNG(png_base, true, true, false, true).isOk());
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("bm-charset.png"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("bm-map01.png"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("bm-map02.png"))));
}

void TestStateExport::testSaveVChar64V6MapNamesChunkRoundTripAndUnknownChunkSkip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Unnamed multi-map project writes v6 with zero metadata chunk overhead.
    State unnamed;
    unnamed.mapAdd();
    const QString unnamed_path = temp_dir.filePath(QStringLiteral("unnamed.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(unnamed, unnamed_path).isOk());
    const QByteArray unnamed_bytes = ReadWholeFile(unnamed_path);
    QCOMPARE(static_cast<uint8_t>(unnamed_bytes[5]), uint8_t { 6U });
    QCOMPARE(static_cast<uint8_t>(unnamed_bytes[sizeof(StateImport::VChar64Header) + 13]), uint8_t { 0U });

    // Named multi-map project emits v6 with kV6FlagHasMetadataChunks and MNAM chunk.
    State named;
    named.mapAdd();
    named.mapAdd();
    named.mapRename(0, QStringLiteral("Overworld"));
    named.mapRename(2, QStringLiteral("Cavern — B2"));
    const QString v6_path = temp_dir.filePath(QStringLiteral("named.vchar64proj"));
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(named, v6_path);
    QVERIFY(save_result.isOk());
    const QByteArray v6_bytes = ReadWholeFile(v6_path);
    QCOMPARE(static_cast<qint64>(v6_bytes.size()), save_result.value());
    QCOMPARE(static_cast<uint8_t>(v6_bytes[5]), uint8_t { 6U });
    QCOMPARE(
        static_cast<uint8_t>(v6_bytes[sizeof(StateImport::VChar64Header) + 13])
            & StateImport::kV6FlagHasMetadataChunks,
        StateImport::kV6FlagHasMetadataChunks);

    // Reload and verify UTF-8 names + empty middle map round-trip accurately.
    State reloaded;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, v6_path);
    QVERIFY(load_result.isOk());
    QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(v6_bytes.size()));
    QCOMPARE(reloaded.getMapCount(), 3);
    QCOMPARE(reloaded.getMapName(0), QStringLiteral("Overworld"));
    QCOMPARE(reloaded.getMapName(1), QString());
    QCOMPARE(reloaded.getMapName(2), QStringLiteral("Cavern — B2"));

    // Forward-compatibility: appending an unrecognized FourCC chunk loads cleanly with a warning.
    QByteArray with_unknown_chunk = v6_bytes;
    with_unknown_chunk.append("TEST", 4);
    with_unknown_chunk.append("\x04\x00\x00\x00", 4);
    with_unknown_chunk.append("ABCD", 4);
    QBuffer unknown_buffer(&with_unknown_chunk);
    QVERIFY(unknown_buffer.open(QIODevice::ReadOnly));
    State loaded_unknown;
    const vchar64::Result<vchar64::ImportReport> unknown_result = StateImport::loadVChar64(loaded_unknown, unknown_buffer);
    QVERIFY(unknown_result.isOk());
    QVERIFY(!unknown_result.value().warnings.isEmpty());
    QCOMPARE(loaded_unknown.getMapName(0), QStringLiteral("Overworld"));
    QCOMPARE(loaded_unknown.getMapName(2), QStringLiteral("Cavern — B2"));

    // Truncated trailing chunk is rejected with FileReadFailed.
    QByteArray truncated = v6_bytes.left(v6_bytes.size() - 3);
    QBuffer truncated_buffer(&truncated);
    QVERIFY(truncated_buffer.open(QIODevice::ReadOnly));
    State loaded_truncated;
    const vchar64::Result<vchar64::ImportReport> truncated_result = StateImport::loadVChar64(
        loaded_truncated,
        truncated_buffer);
    QVERIFY(!truncated_result.isOk());
    QCOMPARE(truncated_result.error().code, vchar64::ErrorCode::FileReadFailed);
}

void TestStateExport::test32x32ArbitraryV6SaveAndTilesExportRawAsmC()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. 32x32 Arbitrary Bitmap Hi-Res (4 tiles, 1,024 chars -> 4,096 16-bit tile entries).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1024);
        for (size_t i = 0U; i < charset.size(); ++i) {
            charset[i] = static_cast<uint8_t>((i * 19U + 7U) & 0xFFU);
        }
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(4);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(4);
        tile_screen_colors = { 0x10U, 0x21U, 0x32U, 0x43U };

        constexpr size_t kTileArea = 32U * 32U;
        std::vector<uint16_t> tile_table(4U * kTileArea, uint16_t { 0U });
        // Distinct corner values across tile 0 including indices >= 256.
        tile_table[0U] = 0x0101U; // (0, 0)
        tile_table[31U] = 0x0222U; // (31, 0)
        tile_table[31U * 32U] = 0x0333U; // (0, 31)
        tile_table[31U * 32U + 31U] = 0x03FFU; // (31, 31)
        tile_table[3U * kTileArea + 31U * 32U + 31U] = 0x03FEU; // Last entry of tile 3.

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            tile_table,
            State::CHARACTER_MODE_BITMAP_HIRES,
            tile_screen_colors,
            { State::ScreenColorMapBuffer { 0x10U, 0x21U, 0x32U, 0x43U } }));

        State::ExportProperties export_properties = state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_SCREEN_COLORS);
        export_properties.addresses[3] = 0x4800U;
        state.setExportPropertiesDirect(export_properties);

        // (1) v6 save + reload round-trip.
        const QString project_path = temp_dir.filePath(QStringLiteral("huge32.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, project_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));
        const QByteArray project_bytes = ReadWholeFile(project_path);
        QCOMPARE(static_cast<uint8_t>(project_bytes[5]), uint8_t { 6U });

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(reloaded.tileProperties(), state.tileProperties());
        QCOMPARE(reloaded.tileTable(), state.tileTable());
        QCOMPARE(reloaded.charset(), state.charset());

        // (2) RAW export: 4,096 16-bit LE words = 8,192 bytes.
        QVERIFY(state.exportRaw(temp_dir.filePath(QStringLiteral("huge.bin")), export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("huge-charset.bin"))).size(), 8192);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("huge-map.bin"))).size(), 4);
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("huge-screen-colors.bin"))));

        const QByteArray raw_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("huge-tiles.bin")));
        QCOMPARE(raw_tiles.size(), 8192);
        const auto read_word_at = [&raw_tiles](size_t word_index) {
            return qFromLittleEndian<quint16>(
                reinterpret_cast<const uchar*>(raw_tiles.constData() + word_index * 2U));
        };
        QCOMPARE(read_word_at(0U), quint16 { 0x0101U });
        QCOMPARE(read_word_at(31U), quint16 { 0x0222U });
        QCOMPARE(read_word_at(31U * 32U), quint16 { 0x0333U });
        QCOMPARE(read_word_at(31U * 32U + 31U), quint16 { 0x03FFU });
        QCOMPARE(read_word_at(3U * kTileArea + 31U * 32U + 31U), quint16 { 0x03FEU });

        // (3) PRG export: 2-byte LE load address ($4800) + 8,192 bytes = 8,194 bytes.
        QVERIFY(state.exportPRG(temp_dir.filePath(QStringLiteral("huge.prg")), export_properties).isOk());
        const QByteArray prg_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("huge-tiles.prg")));
        QCOMPARE(prg_tiles.size(), 8194);
        QCOMPARE(
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_tiles.constData())),
            quint16 { 0x4800U });
        QCOMPARE(prg_tiles.mid(2), raw_tiles);

        // (4) ASM export: `.word` entries contain the corner 16-bit indices.
        QVERIFY(state.exportAsm(temp_dir.filePath(QStringLiteral("huge.s")), export_properties).isOk());
        const QString asm_tiles = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("huge-tiles.s"))));
        QVERIFY(asm_tiles.contains(QStringLiteral(".word")));
        QVERIFY(asm_tiles.contains(QStringLiteral("$0101")));
        QVERIFY(asm_tiles.contains(QStringLiteral("$0222")));
        QVERIFY(asm_tiles.contains(QStringLiteral("$0333")));
        QVERIFY(asm_tiles.contains(QStringLiteral("$03ff")));
        QVERIFY(asm_tiles.contains(QStringLiteral("$03fe")));

        // (5) C export: valid C17 `const uint16_t tiles[4096]`, syntax-checked via host compiler.
        QVERIFY(state.exportC(temp_dir.filePath(QStringLiteral("huge.c")), export_properties).isOk());
        const QString c_tiles_path = temp_dir.filePath(QStringLiteral("huge-tiles.c"));
        const QString c_tiles = QString::fromUtf8(ReadWholeFile(c_tiles_path));
        QVERIFY(c_tiles.contains(QStringLiteral("const uint16_t tiles[4096]")));
        QVERIFY(c_tiles.contains(QStringLiteral("0x0101")));
        QVERIFY(c_tiles.contains(QStringLiteral("0x03ff")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_tiles_path);
    }

    // 2. 32x32 Arbitrary Text Hi-Res (2 tiles, 256 chars -> 8-bit `-tiles.bin` of 2,048 bytes).
    {
        State text_state;
        std::vector<uint16_t> tile_table(2U * 1024U, uint16_t { 0U });
        tile_table[0U] = 0x41U;
        tile_table[1023U] = 0xFEU;
        tile_table[1024U + 1023U] = 0xFFU;
        QVERIFY(text_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tile_table,
            State::CHARACTER_MODE_HIRES));

        State::ExportProperties export_properties = text_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_TILES);
        QVERIFY(text_state.exportRaw(temp_dir.filePath(QStringLiteral("text32.bin")), export_properties).isOk());
        const QByteArray raw_text_tiles = ReadWholeFile(temp_dir.filePath(QStringLiteral("text32-tiles.bin")));
        QCOMPARE(raw_text_tiles.size(), 2048);
        QCOMPARE(static_cast<uint8_t>(raw_text_tiles[0]), uint8_t { 0x41U });
        QCOMPARE(static_cast<uint8_t>(raw_text_tiles[1023]), uint8_t { 0xFEU });
        QCOMPARE(static_cast<uint8_t>(raw_text_tiles[2047]), uint8_t { 0xFFU });
    }
}

void TestStateExport::testSaveVChar64V6PerCharDefAndMetadataRoundTripAndV5Compat()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Plain Text/ECM project without metadata writes v6 with zeroed reserved[4] (no chunks).
    {
        State plain_state;
        plain_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        plain_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        const QString plain_path = temp_dir.filePath(QStringLiteral("plain_ecm_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(plain_state, plain_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));
        const QByteArray raw = ReadWholeFile(plain_path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)));
        StateImport::VChar64Header header { };
        std::memcpy(&header, raw.constData(), sizeof(header));
        StateImport::VChar64V5ExtHeader ext_header { };
        std::memcpy(&ext_header, raw.constData() + sizeof(header), sizeof(ext_header));
        QCOMPARE(header.version, uint8_t { 6U });
        QCOMPARE(ext_header.reserved[4], uint8_t { 0U });
    }

    // 2. Full v6 Bitmap_MC + PER_CHAR_DEF + CHCL + CHMT + TLTG + TLNM round-trip.
    {
        State source_state;
        std::vector<uint16_t> tile_table = { 0U, 1U, 2U, 3U, 260U, 261U, 262U, 263U };
        QVERIFY(source_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(2),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tile_table,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(2),
            { State::ScreenColorMapBuffer(2U, State::kDefaultScreenColor) }));
        source_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        source_state.setCharColorDirect(0, 2U);
        source_state.setCharColorDirect(263, 14U);
        source_state.setCharScreenColorDirect(0, 0x73U);
        source_state.setCharScreenColorDirect(263, 0xA5U);
        source_state.setCharMaterialDirect(0, 3U);
        source_state.setCharMaterialDirect(263, 15U);
        source_state.setTileTagDirect(0, 0x42U);
        source_state.setTileTagDirect(1, 0xFFU);
        source_state.setTileNameDirect(0, QStringLiteral("Cactus"));
        source_state.setTileNameDirect(1, QStringLiteral("Puddle"));

        State::ExportProperties export_properties = source_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS);
        export_properties.addresses[6] = 0x6400U;
        export_properties.addresses[7] = 0x6800U;
        source_state.setExportPropertiesDirect(export_properties);

        const QString v6_path = temp_dir.filePath(QStringLiteral("full_meta_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, v6_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));
        const QByteArray raw = ReadWholeFile(v6_path);
        QCOMPARE(static_cast<qint64>(raw.size()), save_result.value());

        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, v6_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(loaded_state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(loaded_state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(loaded_state.activeCharCount(), 300);
        QCOMPARE(loaded_state.charColors()[0], uint8_t { 2U });
        QCOMPARE(loaded_state.charColors()[263], uint8_t { 14U });
        QCOMPARE(loaded_state.getScreenColorForChar(0), uint8_t { 0x73U });
        QCOMPARE(loaded_state.getScreenColorForChar(263), uint8_t { 0xA5U });
        QCOMPARE(loaded_state.getCharMaterial(0), uint8_t { 3U });
        QCOMPARE(loaded_state.getCharMaterial(263), uint8_t { 15U });
        QCOMPARE(loaded_state.getTileTag(0), uint8_t { 0x42U });
        QCOMPARE(loaded_state.getTileTag(1), uint8_t { 0xFFU });
        QCOMPARE(loaded_state.getTileName(0), QStringLiteral("Cactus"));
        QCOMPARE(loaded_state.getTileName(1), QStringLiteral("Puddle"));
        QVERIFY((loaded_state.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QVERIFY((loaded_state.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(loaded_state.exportProperties().addresses[6], uint16_t { 0x6400U });
        QCOMPARE(loaded_state.exportProperties().addresses[7], uint16_t { 0x6800U });
    }

    // 3. Text project with only CHMT/TLTG export flags & custom addresses (all zero values -> count == 0).
    {
        State source_state;
        State::ExportProperties export_properties = source_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS);
        export_properties.addresses[6] = 0x7000U;
        export_properties.addresses[7] = 0x7400U;
        source_state.setExportPropertiesDirect(export_properties);

        const QString v6_path = temp_dir.filePath(QStringLiteral("flags_only_v6.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, v6_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, v6_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(loaded_state.charMaterials().empty());
        QVERIFY(loaded_state.tileTags().empty());
        QVERIFY((loaded_state.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QVERIFY((loaded_state.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(loaded_state.exportProperties().addresses[6], uint16_t { 0x7000U });
        QCOMPARE(loaded_state.exportProperties().addresses[7], uint16_t { 0x7400U });
    }
}

void TestStateExport::testExportPerCharDefColorsMaterialsTileTagsAndNamedTileComments()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. ECM mode + PER_CHAR_DEF: `-colors` and `-materials` must export all 256 bytes
    //    (preserving ECM banks 1..3 at 64..255), and `-tile-tags` exports maxTiles() bytes
    //    across RAW, PRG, ASM, and C.
    {
        State ecm_state;
        std::vector<uint16_t> tile_table = {
            0x00U,
            0x41U,
            0x82U,
            0xC3U, // Tile 0.
            0x01U,
            0x42U,
            0x83U,
            0xC4U, // Tile 1.
            0x02U,
            0x43U,
            0x84U,
            0xC5U, // Tile 2.
        };
        QVERIFY(ecm_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 1),
            { State::MapBuffer { 0U, 1U, 2U } },
            { },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 },
            tile_table,
            State::CHARACTER_MODE_EXTENDED_COLOR));
        ecm_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        ecm_state.setCharColorDirect(0x00, 3U);
        ecm_state.setCharColorDirect(0xC3, 14U); // ECM bank 3.
        ecm_state.setCharMaterialDirect(0x00, 2U);
        ecm_state.setCharMaterialDirect(0xC3, 11U); // ECM bank 3.
        ecm_state.setTileTagDirect(0, 10U);
        ecm_state.setTileTagDirect(1, 20U);
        ecm_state.setTileTagDirect(2, 250U);

        State::ExportProperties export_properties = ecm_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS
            | State::EXPORT_FEATURE_TILES);
        export_properties.addresses[2] = 0x4410U;
        export_properties.addresses[6] = 0x5420U;
        export_properties.addresses[7] = 0x5830U;

        // Export unnamed RAW & PRG first to compare against named RAW & PRG below.
        const QString raw_unnamed_base = temp_dir.filePath(QStringLiteral("ecm_unnamed.bin"));
        QVERIFY(ecm_state.exportRaw(raw_unnamed_base, export_properties).isOk());
        const QByteArray raw_colors = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-colors.bin")));
        const QByteArray raw_materials = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-materials.bin")));
        const QByteArray raw_tags = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-tile-tags.bin")));
        const QByteArray raw_tiles_unnamed = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-tiles.bin")));

        QCOMPARE(raw_colors.size(), 256);
        QCOMPARE(static_cast<uint8_t>(raw_colors[0x00]), uint8_t { 3U });
        QCOMPARE(static_cast<uint8_t>(raw_colors[0xC3]), uint8_t { 14U });
        QCOMPARE(raw_materials.size(), 256);
        QCOMPARE(static_cast<uint8_t>(raw_materials[0x00]), uint8_t { 2U });
        QCOMPARE(static_cast<uint8_t>(raw_materials[0xC3]), uint8_t { 11U });
        QCOMPARE(raw_tags.size(), 3);
        QCOMPARE(static_cast<uint8_t>(raw_tags[0]), uint8_t { 10U });
        QCOMPARE(static_cast<uint8_t>(raw_tags[1]), uint8_t { 20U });
        QCOMPARE(static_cast<uint8_t>(raw_tags[2]), uint8_t { 250U });

        const QString prg_unnamed_base = temp_dir.filePath(QStringLiteral("ecm_unnamed.prg"));
        QVERIFY(ecm_state.exportPRG(prg_unnamed_base, export_properties).isOk());
        const QByteArray prg_materials = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-materials.prg")));
        const QByteArray prg_tags = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-tile-tags.prg")));
        const QByteArray prg_tiles_unnamed = ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_unnamed-tiles.prg")));
        QCOMPARE(prg_materials.size(), 2 + 256);
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_materials.constData())), quint16 { 0x5420U });
        QCOMPARE(static_cast<uint8_t>(prg_materials[2 + 0xC3]), uint8_t { 11U });
        QCOMPARE(prg_tags.size(), 2 + 3);
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_tags.constData())), quint16 { 0x5830U });
        QCOMPARE(static_cast<uint8_t>(prg_tags[2 + 2]), uint8_t { 250U });

        // Now add tile names (including adversarial C comment delimiters) and export RAW, PRG, ASM, C.
        ecm_state.setTileNameDirect(0, QStringLiteral("Cactus"));
        ecm_state.setTileNameDirect(1, QString()); // Unnamed tile must not emit a name comment.
        ecm_state.setTileNameDirect(2, QStringLiteral("Foo*/Bar/*Baz"));

        const QString raw_named_base = temp_dir.filePath(QStringLiteral("ecm_named.bin"));
        QVERIFY(ecm_state.exportRaw(raw_named_base, export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-tiles.bin"))), raw_tiles_unnamed);

        const QString prg_named_base = temp_dir.filePath(QStringLiteral("ecm_named.prg"));
        QVERIFY(ecm_state.exportPRG(prg_named_base, export_properties).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-tiles.prg"))), prg_tiles_unnamed);

        const QString asm_base = temp_dir.filePath(QStringLiteral("ecm_named.asm"));
        QVERIFY(ecm_state.exportAsm(asm_base, export_properties).isOk());
        const QString asm_materials = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-materials.asm"))));
        const QString asm_tags = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-tile-tags.asm"))));
        const QString asm_tiles = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-tiles.asm"))));
        QVERIFY(asm_materials.contains(QStringLiteral("MATERIALS_COUNT = 256")));
        QVERIFY(asm_tags.contains(QStringLiteral("TILE_TAGS_COUNT = 3")));
        QVERIFY(asm_tiles.contains(QStringLiteral("; Tile 0: Cactus\n")));
        QVERIFY(!asm_tiles.contains(QStringLiteral("; Tile 1:")));
        QVERIFY(asm_tiles.contains(QStringLiteral("; Tile 2: Foo*/Bar/*Baz\n")));
        QVERIFY(asm_tiles.contains(QStringLiteral("TILES_COUNT = 12")));

        const QString c_base = temp_dir.filePath(QStringLiteral("ecm_named.c"));
        QVERIFY(ecm_state.exportC(c_base, export_properties).isOk());
        const QString c_materials = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-materials.c"))));
        const QString c_tags = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_named-tile-tags.c"))));
        const QString c_tiles_path = temp_dir.filePath(QStringLiteral("ecm_named-tiles.c"));
        const QString c_tiles = QString::fromUtf8(ReadWholeFile(c_tiles_path));
        QVERIFY(c_materials.contains(QStringLiteral("const uint8_t materials[256] = {")));
        QVERIFY(c_tags.contains(QStringLiteral("const uint8_t tile_tags[3] = {")));
        QVERIFY(c_tiles.contains(QStringLiteral("/* Tile 0: Cactus */\n")));
        QVERIFY(!c_tiles.contains(QStringLiteral("/* Tile 1:")));
        QVERIFY(c_tiles.contains(QStringLiteral("/* Tile 2: Foo_Bar_Baz */\n")));
        QVERIFY(!c_tiles.contains(QStringLiteral("Foo*/")));

        VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_tiles_path);
    }

    // 2. Bitmap_MC + PER_CHAR_DEF: `-screen-colors` exports activeCharCount() bytes of _charScreenColors.
    {
        State bitmap_state;
        QVERIFY(bitmap_state.assignImportedBuffers(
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
        bitmap_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        bitmap_state.setCharScreenColorDirect(0, 0x24U);
        bitmap_state.setCharScreenColorDirect(299, 0xD8U);

        State::ExportProperties export_properties = bitmap_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_SCREEN_COLORS);
        const QString bitmap_base = temp_dir.filePath(QStringLiteral("bmp_perchar.bin"));
        QVERIFY(bitmap_state.exportRaw(bitmap_base, export_properties).isOk());
        const QByteArray raw_screen_colors = ReadWholeFile(
            temp_dir.filePath(QStringLiteral("bmp_perchar-screen-colors.bin")));
        QCOMPARE(raw_screen_colors.size(), 300);
        QCOMPARE(static_cast<uint8_t>(raw_screen_colors[0]), uint8_t { 0x24U });
        QCOMPARE(static_cast<uint8_t>(raw_screen_colors[299]), uint8_t { 0xD8U });
    }
}

void TestStateExport::testSaveVChar64PromotesToV6ForCustomAddresses4()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State source_state;
    State::ExportProperties export_properties = source_state.exportProperties();
    export_properties.addresses[4] = 0x6000U;
    source_state.setExportPropertiesDirect(export_properties);

    const QString path = temp_dir.filePath(QStringLiteral("custom_addr4.vchar64proj"));
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, path);
    QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

    const QByteArray raw = ReadWholeFile(path);
    QVERIFY(raw.size() >= 6);
    QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 6U });

    State loaded_state;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, path);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
    QCOMPARE(loaded_state.exportProperties().addresses[4], uint16_t { 0x6000U });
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
        const vchar64::Result<qint64> asm_result = StateExport::saveTilesAsm16(
            asm_path,
            words.data(),
            words.size(),
            2U,
            tile_names,
            QStringLiteral("tiles16"));
        QVERIFY2(asm_result.isOk(), qPrintable(asm_result.isOk() ? QString() : asm_result.error().detail));
        const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
        QVERIFY(asm_text.contains(QStringLiteral("; Tile 0: Hero_Top\n")));
        QVERIFY(asm_text.contains(QStringLiteral(".word $0001,$0102\t; 0\n")));
        QVERIFY(asm_text.contains(QStringLiteral("; Tile 1: Bad*/Name\n")));
        QVERIFY(asm_text.contains(QStringLiteral(".word $0203,$03ff\t; 2\n")));

        const QString c_path = temp_dir.filePath(QStringLiteral("tiles16.c"));
        const vchar64::Result<qint64> c_result = StateExport::saveTilesC16(
            c_path,
            words.data(),
            words.size(),
            2U,
            tile_names,
            QStringLiteral("tiles16"));
        QVERIFY2(c_result.isOk(), qPrintable(c_result.isOk() ? QString() : c_result.error().detail));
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

        State::ExportProperties text_export_properties = text_state.exportProperties();
        text_export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_KERNING);
        const QString text_base = temp_dir.filePath(QStringLiteral("text_counts.bin"));
        QVERIFY(text_state.exportRaw(text_base, text_export_properties).isOk());
        QCOMPARE(
            static_cast<size_t>(ReadWholeFile(temp_dir.filePath(QStringLiteral("text_counts-tiles.bin"))).size()),
            text_state.exportTilesByteCount());
        QCOMPARE(
            static_cast<size_t>(ReadWholeFile(temp_dir.filePath(QStringLiteral("text_counts-kerning.bin"))).size()),
            text_state.exportKerningByteCount());
    }
    {
        State bitmap_state;
        QVERIFY(bitmap_state.assignImportedBuffers(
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

        // 4 tiles x (2x1) x 2 bytes/char (activeCharCount == 300 > 256) = 16 bytes.
        QCOMPARE(bitmap_state.exportTilesByteCount(), static_cast<size_t>(16U));

        for (const State::ForegroundColorMode foreground_mode : {
                 State::FOREGROUND_COLOR_PER_TILE,
                 State::FOREGROUND_COLOR_PER_CHAR,
                 State::FOREGROUND_COLOR_PER_CHAR_DEF,
             }) {
            bitmap_state.setForegroundColorModeDirect(foreground_mode);
            State::ExportProperties export_properties = bitmap_state.exportProperties();
            export_properties.features = static_cast<uint16_t>(
                State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_SCREEN_COLORS);
            const QString base = temp_dir.filePath(
                QStringLiteral("bmp_counts_%1.bin").arg(static_cast<int>(foreground_mode)));
            QVERIFY(bitmap_state.exportRaw(base, export_properties).isOk());
            QCOMPARE(
                static_cast<size_t>(
                    ReadWholeFile(State::filenameFixSuffix(base, State::EXPORT_FEATURE_TILES)).size()),
                bitmap_state.exportTilesByteCount());
            QCOMPARE(
                static_cast<size_t>(
                    ReadWholeFile(State::filenameFixSuffix(base, State::EXPORT_FEATURE_SCREEN_COLORS)).size()),
                bitmap_state.exportScreenColorsByteCount());
        }
    }
}

void TestStateExport::testWideMapEntitiesSentinelAndTriggerZonesBinaryAndAsm()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const std::vector<vchar64::EntityType> types = vchar64::MakeDefaultEntityTypes();
    vchar64::MapEntityLayer wide_layer;
    // Place an entity at x=255 (0x00FF) on a 512x16 wide map so low byte 0xFF
    // would collide with a 1-byte sentinel.
    wide_layer.entities.push_back(vchar64::MapEntity { 255U, 3U, 1U, { 0x11U, 0x22U, 0U, 0U } });
    wide_layer.zones.push_back(vchar64::MapTriggerZone { 260U, 4U, 300U, 10U, 7U, QStringLiteral("Airlock") });

    const QSize wide_size(512, 16);
    const QSize room_size(40, 16);

    const QString raw_path = temp_dir.filePath(QStringLiteral("wide_ent.raw"));
    QVERIFY(StateExport::saveEntitiesRaw(
        raw_path, wide_layer, types, wide_size, room_size, vchar64::EntitySortOrder::kByX)
            .isOk());
    const QByteArray expected_wide_raw = QByteArray::fromHex(
        "ff000300011122" // Entity: x=255 LE, y=3 LE, type=1 (Enemy), params={0x11, 0x22}
        "ffff" // Wide entity end sentinel
        "040104002c010a0007" // Zone: x=260 LE, y=4 LE, w=300 LE, h=10 LE, tag=7
        "ffff"); // Wide zone end sentinel
    QCOMPARE(ReadWholeFile(raw_path), expected_wide_raw);

    const QString prg_path = temp_dir.filePath(QStringLiteral("wide_ent.prg"));
    QVERIFY(StateExport::saveEntitiesPRG(
        prg_path, wide_layer, types, wide_size, room_size, vchar64::EntitySortOrder::kByX, 0x5C00U)
            .isOk());
    const QByteArray prg_bytes = ReadWholeFile(prg_path);
    QCOMPARE(prg_bytes.size(), expected_wide_raw.size() + 2);
    QCOMPARE(static_cast<uint8_t>(prg_bytes[0]), uint8_t { 0x00U });
    QCOMPARE(static_cast<uint8_t>(prg_bytes[1]), uint8_t { 0x5CU });
    QCOMPARE(prg_bytes.mid(2), expected_wide_raw);

    const QString asm_tass_path = temp_dir.filePath(QStringLiteral("wide_ent_64tass.asm"));
    QVERIFY(StateExport::saveEntitiesAsm(
        asm_tass_path,
        wide_layer,
        types,
        wide_size,
        room_size,
        vchar64::EntitySortOrder::kByX,
        QStringLiteral("wide_ents"),
        vchar64::AsmDialect::k64tass)
            .isOk());
    const QString asm_tass = QString::fromUtf8(ReadWholeFile(asm_tass_path));
    QVERIFY(asm_tass.contains(QStringLiteral(".word $00ff, $0003")));
    QCOMPARE(asm_tass.count(QStringLiteral(".word $ffff\t; end sentinel")), 2);
    QVERIFY(!asm_tass.contains(QStringLiteral(".byte $ff\t; end sentinel")));
    const qsizetype tass_zones_pos = asm_tass.indexOf(QStringLiteral("wide_ents_zones"));
    const qsizetype tass_zone_sentinel_pos = asm_tass.lastIndexOf(QStringLiteral(".word $ffff\t; end sentinel"));
    const qsizetype tass_zones_count_pos = asm_tass.indexOf(QStringLiteral("WIDE_ENTS_ZONES_COUNT"));
    QVERIFY(tass_zones_pos >= 0 && tass_zone_sentinel_pos > tass_zones_pos && tass_zones_count_pos > tass_zone_sentinel_pos);

    const QString asm_acme_path = temp_dir.filePath(QStringLiteral("wide_ent_acme.asm"));
    QVERIFY(StateExport::saveEntitiesAsm(
        asm_acme_path,
        wide_layer,
        types,
        wide_size,
        room_size,
        vchar64::EntitySortOrder::kByX,
        QStringLiteral("wide_ents"),
        vchar64::AsmDialect::kAcme)
            .isOk());
    const QString asm_acme = QString::fromUtf8(ReadWholeFile(asm_acme_path));
    QCOMPARE(asm_acme.count(QStringLiteral("!word $ffff\t; end sentinel")), 2);
    const qsizetype acme_zones_pos = asm_acme.indexOf(QStringLiteral("wide_ents_zones"));
    const qsizetype acme_zone_sentinel_pos = asm_acme.lastIndexOf(QStringLiteral("!word $ffff\t; end sentinel"));
    const qsizetype acme_zones_count_pos = asm_acme.indexOf(QStringLiteral("WIDE_ENTS_ZONES_COUNT"));
    QVERIFY(acme_zones_pos >= 0 && acme_zone_sentinel_pos > acme_zones_pos && acme_zones_count_pos > acme_zone_sentinel_pos);

    // Narrow map ASM must also emit matching 1-byte $ff end sentinels for both entities and zones.
    vchar64::MapEntityLayer narrow_layer;
    narrow_layer.entities.push_back(vchar64::MapEntity { 12U, 3U, 0U, { 1U, 0U, 0U, 0U } });
    narrow_layer.zones.push_back(vchar64::MapTriggerZone { 2U, 4U, 8U, 5U, 9U, QStringLiteral("Entry") });
    const QString narrow_tass_path = temp_dir.filePath(QStringLiteral("narrow_ent_64tass.asm"));
    QVERIFY(StateExport::saveEntitiesAsm(
        narrow_tass_path,
        narrow_layer,
        types,
        QSize(40, 25),
        QSize(40, 25),
        vchar64::EntitySortOrder::kByX,
        QStringLiteral("narrow_ents"),
        vchar64::AsmDialect::k64tass)
            .isOk());
    const QString narrow_tass = QString::fromUtf8(ReadWholeFile(narrow_tass_path));
    QCOMPARE(narrow_tass.count(QStringLiteral(".byte $ff\t; end sentinel")), 2);
    const qsizetype narrow_zones_pos = narrow_tass.indexOf(QStringLiteral("narrow_ents_zones"));
    const qsizetype narrow_zone_sentinel_pos = narrow_tass.lastIndexOf(QStringLiteral(".byte $ff\t; end sentinel"));
    const qsizetype narrow_zones_count_pos = narrow_tass.indexOf(QStringLiteral("NARROW_ENTS_ZONES_COUNT"));
    QVERIFY(narrow_zones_pos >= 0 && narrow_zone_sentinel_pos > narrow_zones_pos
        && narrow_zones_count_pos > narrow_zone_sentinel_pos);
}

void TestStateExport::testSaveKerningAsmRespectsAsmDialects()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    vchar64::FontKerningTable table;
    table.enabled = true;
    table.defaultTrackingPx = 1U;
    table.glyphs = {
        vchar64::GlyphSpacingMetric { 0, 7U, U'A' },
        vchar64::GlyphSpacingMetric { 1, 6U, U'V' },
        vchar64::GlyphSpacingMetric { 0, 5U, U'T' },
    };
    table.setPairDelta(0U, 1U, -2);

    // 1. KickAssembler: `//` comments, `.const` constants, `label:` labels, `.byte` directives.
    const QString kick_path = temp_dir.filePath(QStringLiteral("kern_kick.asm"));
    QVERIFY(StateExport::saveKerningAsm(kick_path, table, 1, 1, vchar64::AsmDialect::kKickAssembler).isOk());
    const QString kick_text = QString::fromUtf8(ReadWholeFile(kick_path));
    QVERIFY(kick_text.contains(QStringLiteral("// Exported using VChar64")));
    QVERIFY(kick_text.contains(QStringLiteral("kerning_header:\n.byte ")));
    QVERIFY(kick_text.contains(QStringLiteral("kerning_pairs:\n")));
    QVERIFY(kick_text.contains(QStringLiteral("// tile 0 ('A') + tile 1 ('V') -> -2 px")));
    QVERIFY(kick_text.contains(QStringLiteral(".const KERNING_GLYPH_COUNT = 3\n")));
    QVERIFY(kick_text.contains(QStringLiteral(".const KERNING_PAIR_COUNT = 1\n")));
    QVERIFY(!kick_text.contains(QStringLiteral("; ")));

    // 2. ACME: `;` comments, `!byte` directives, uncolonized labels, plain `=` constants.
    const QString acme_path = temp_dir.filePath(QStringLiteral("kern_acme.asm"));
    QVERIFY(StateExport::saveKerningAsm(acme_path, table, 1, 1, vchar64::AsmDialect::kAcme).isOk());
    const QString acme_text = QString::fromUtf8(ReadWholeFile(acme_path));
    QVERIFY(acme_text.contains(QStringLiteral("; Exported using VChar64")));
    QVERIFY(acme_text.contains(QStringLiteral("kerning_header\n!byte ")));
    QVERIFY(acme_text.contains(QStringLiteral("kerning_left_margins\n!byte ")));
    QVERIFY(acme_text.contains(QStringLiteral("KERNING_GLYPH_COUNT = 3\n")));
    QVERIFY(acme_text.contains(QStringLiteral("KERNING_PAIR_COUNT = 1\n")));

    // 3. DASM: `;` comments, `    dc.b` directives, colonized labels, plain `=` constants.
    const QString dasm_path = temp_dir.filePath(QStringLiteral("kern_dasm.asm"));
    QVERIFY(StateExport::saveKerningAsm(dasm_path, table, 1, 1, vchar64::AsmDialect::kDasm).isOk());
    const QString dasm_text = QString::fromUtf8(ReadWholeFile(dasm_path));
    QVERIFY(dasm_text.contains(QStringLiteral("; Exported using VChar64")));
    QVERIFY(dasm_text.contains(QStringLiteral("kerning_header:\n    dc.b ")));
    QVERIFY(dasm_text.contains(QStringLiteral("kerning_advance_widths:\n    dc.b ")));
    QVERIFY(dasm_text.contains(QStringLiteral("KERNING_GLYPH_COUNT = 3\n")));
    QVERIFY(dasm_text.contains(QStringLiteral("KERNING_PAIR_COUNT = 1\n")));

    // 4. exportProjectAssets forwards properties.asmDialect into saveKerningAsm.
    State state;
    state.setFontKerningDirect(table);
    State::ExportProperties export_properties = state.exportProperties();
    export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_KERNING);
    export_properties.asmDialect = vchar64::AsmDialect::kAcme;
    const QString base_path = temp_dir.filePath(QStringLiteral("proj.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, base_path, export_properties, State::EXPORT_FORMAT_ASM).isOk());
    const QString exported_kern = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("proj-kerning.asm"))));
    QVERIFY(exported_kern.contains(QStringLiteral("!byte ")));
}

void TestStateExport::testBundledMultiMapEntitiesDeduplicatesConstantsAndSingleUndoStep()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setMapSize(QSize(8, 4));
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);

    state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer0;
    layer0.entities.push_back(vchar64::MapEntity { 1U, 1U, 0U, { 1U, 0U, 0U, 0U } });
    state.setMapEntityLayer(0, layer0);

    vchar64::MapEntityLayer layer1;
    layer1.entities.push_back(vchar64::MapEntity { 3U, 2U, 1U, { 2U, 5U, 0U, 0U } });
    state.setMapEntityLayer(1, layer1);

    state.clearUndoStack();
    QCOMPARE(state.undoStack()->count(), 0);

    State::ExportProperties export_properties = state.exportProperties();
    export_properties.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_ENTITIES);
    export_properties.asmDialect = vchar64::AsmDialect::kKickAssembler;
    export_properties.bundleSingleFile = true;

    const QString bundle_asm_path = temp_dir.filePath(QStringLiteral("multimap_bundle.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, bundle_asm_path, export_properties, State::EXPORT_FORMAT_ASM).isOk());
    QCOMPARE(state.undoStack()->count(), 1);

    const QString asm_text = QString::fromUtf8(ReadWholeFile(bundle_asm_path));
    QCOMPARE(asm_text.count(QStringLiteral(".const ENT_PLAYER = $00")), 1);
    QCOMPARE(asm_text.count(QStringLiteral(".const ENT_ENEMY = $01")), 1);
    QCOMPARE(asm_text.count(QStringLiteral(".const ENT_ITEM = $02")), 1);
    QCOMPARE(asm_text.count(QStringLiteral(".const ENT_DOOR = $03")), 1);
    QVERIFY(asm_text.contains(QStringLiteral("entities01:")));
    QVERIFY(asm_text.contains(QStringLiteral("entities02:")));
    QVERIFY(asm_text.contains(QStringLiteral("ENT_ENEMY")));

    // Bundled ISO C17 with 2 maps emits `#define ENT_*` once, pushes 1 undo step, and compiles cleanly.
    const QString bundle_c_path = temp_dir.filePath(QStringLiteral("multimap_bundle.c"));
    QVERIFY(StateExport::exportProjectAssets(state, bundle_c_path, export_properties, State::EXPORT_FORMAT_C).isOk());
    QCOMPARE(state.undoStack()->count(), 2);

    const QString c_text = QString::fromUtf8(ReadWholeFile(bundle_c_path));
    QCOMPARE(c_text.count(QStringLiteral("#define ENT_PLAYER 0U")), 1);
    QCOMPARE(c_text.count(QStringLiteral("#define ENT_ENEMY 1U")), 1);
    QVERIFY(c_text.contains(QStringLiteral("entities01[1]")));
    QVERIFY(c_text.contains(QStringLiteral("entities02[1]")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), bundle_c_path);
}

void TestStateExport::testCollidingMaterialAndEntityMacrosAndEmptyMaterialsC()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Colliding material names ("Solid", "Solid 2", "Solid") produce 3 distinct macros.
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    for (int i = 0; i < vchar64::MaterialPalette::kMaterialCount; ++i) {
        palette.entries[static_cast<size_t>(i)].name.clear();
    }
    palette.entries[0].name = QStringLiteral("Solid");
    palette.entries[1].name = QStringLiteral("Solid 2");
    palette.entries[2].name = QStringLiteral("Solid");

    static constexpr std::array<uint8_t, 4> kMaterialBytes = { 0U, 1U, 2U, 0U };
    const QString mat_asm_path = temp_dir.filePath(QStringLiteral("mat_collide.asm"));
    QVERIFY(StateExport::saveMaterialsAsm(
        mat_asm_path, kMaterialBytes.data(), kMaterialBytes.size(), palette, QStringLiteral("materials"))
            .isOk());
    const QString mat_asm = QString::fromUtf8(ReadWholeFile(mat_asm_path));
    QVERIFY(mat_asm.contains(QStringLiteral("MAT_SOLID = $00")));
    QVERIFY(mat_asm.contains(QStringLiteral("MAT_SOLID_2 = $01")));
    QVERIFY(mat_asm.contains(QStringLiteral("MAT_SOLID_3 = $02")));

    const QString mat_c_path = temp_dir.filePath(QStringLiteral("mat_collide.c"));
    QVERIFY(StateExport::saveMaterialsC(
        mat_c_path, kMaterialBytes.data(), kMaterialBytes.size(), palette, QStringLiteral("materials"))
            .isOk());
    const QString mat_c = QString::fromUtf8(ReadWholeFile(mat_c_path));
    QVERIFY(mat_c.contains(QStringLiteral("#define MAT_SOLID 0U")));
    QVERIFY(mat_c.contains(QStringLiteral("#define MAT_SOLID_2 1U")));
    QVERIFY(mat_c.contains(QStringLiteral("#define MAT_SOLID_3 2U")));
    QVERIFY(mat_c.contains(QStringLiteral("#define MATERIALS_COUNT 4")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), mat_c_path);

    // 2. Empty materials C export is rejected before touching disk.
    const QString empty_mat_c_path = temp_dir.filePath(QStringLiteral("mat_empty.c"));
    const vchar64::Result<qint64> empty_result = StateExport::saveMaterialsC(
        empty_mat_c_path, kMaterialBytes.data(), 0U, palette, QStringLiteral("materials"));
    QVERIFY(!empty_result.isOk());
    QCOMPARE(empty_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    QVERIFY(!QFileInfo::exists(empty_mat_c_path));

    // 3. Colliding entity names ("Solid", "Solid 2", "Solid") produce 3 distinct macros.
    std::vector<vchar64::EntityType> colliding_types(3U);
    colliding_types[0].typeId = 0U;
    colliding_types[0].name = QStringLiteral("Solid");
    colliding_types[1].typeId = 1U;
    colliding_types[1].name = QStringLiteral("Solid 2");
    colliding_types[2].typeId = 2U;
    colliding_types[2].name = QStringLiteral("Solid");

    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 1U, 1U, 0U, { 0U, 0U, 0U, 0U } });
    layer.entities.push_back(vchar64::MapEntity { 2U, 1U, 1U, { 0U, 0U, 0U, 0U } });
    layer.entities.push_back(vchar64::MapEntity { 3U, 1U, 2U, { 0U, 0U, 0U, 0U } });

    const QString ent_asm_path = temp_dir.filePath(QStringLiteral("ent_collide.asm"));
    QVERIFY(StateExport::saveEntitiesAsm(
        ent_asm_path, layer, colliding_types, QSize(16, 16), QSize(8, 8), vchar64::EntitySortOrder::kByX, QStringLiteral("ents"))
            .isOk());
    const QString ent_asm = QString::fromUtf8(ReadWholeFile(ent_asm_path));
    QVERIFY(ent_asm.contains(QStringLiteral("ENT_SOLID = $00")));
    QVERIFY(ent_asm.contains(QStringLiteral("ENT_SOLID_2 = $01")));
    QVERIFY(ent_asm.contains(QStringLiteral("ENT_SOLID_3 = $02")));

    const QString ent_c_path = temp_dir.filePath(QStringLiteral("ent_collide.c"));
    QVERIFY(StateExport::saveEntitiesC(
        ent_c_path, layer, colliding_types, QSize(16, 16), QSize(8, 8), vchar64::EntitySortOrder::kByX, QStringLiteral("ents"))
            .isOk());
    const QString ent_c = QString::fromUtf8(ReadWholeFile(ent_c_path));
    QVERIFY(ent_c.contains(QStringLiteral("#define ENT_SOLID 0U")));
    QVERIFY(ent_c.contains(QStringLiteral("#define ENT_SOLID_2 1U")));
    QVERIFY(ent_c.contains(QStringLiteral("#define ENT_SOLID_3 2U")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), ent_c_path);
}

void TestStateExport::testRoomSlicedExportEmitsRoomColorsTable()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setMapSize(QSize(4, 2));
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 11U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 12U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 9U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 0U);

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    State::ExportProperties props = state.exportProperties();
    props.features = State::EXPORT_FEATURE_MAP;
    props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    props.asmDialect = vchar64::AsmDialect::k64tass;

    // Without room overrides, no room_colors table is emitted.
    const QString plain_asm = temp_dir.filePath(QStringLiteral("plain.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, plain_asm, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString plain_text = QString::fromUtf8(ReadWholeFile(State::filenameFixSuffix(plain_asm, State::EXPORT_FEATURE_MAP)));
    QVERIFY(!plain_text.contains(QStringLiteral("map_room_colors")));

    // With R1 overridden, both ASM and C room-sliced exports emit `map_room_colors`.
    State::RoomColorOverride r1_ov;
    r1_ov.enabled = true;
    r1_ov.penColors = { 6U, 14U, 3U, 13U, 0U };
    state.setRoomColorOverrideDirect(0, 1, r1_ov);

    const QString rcol_asm = temp_dir.filePath(QStringLiteral("rcol.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, rcol_asm, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString asm_text = QString::fromUtf8(ReadWholeFile(State::filenameFixSuffix(rcol_asm, State::EXPORT_FEATURE_MAP)));
    QVERIFY(asm_text.contains(QStringLiteral("map_room_colors")));
    QVERIFY(asm_text.contains(QStringLiteral(".byte $00, $0b, $0c, $09, $00 ; R0")));
    QVERIFY(asm_text.contains(QStringLiteral(".byte $06, $0e, $03, $0d, $00 ; R1")));

    const QString rcol_c = temp_dir.filePath(QStringLiteral("rcol.c"));
    QVERIFY(StateExport::exportProjectAssets(state, rcol_c, props, State::EXPORT_FORMAT_C).isOk());
    const QString c_map_path = State::filenameFixSuffix(rcol_c, State::EXPORT_FEATURE_MAP);
    const QString c_text = QString::fromUtf8(ReadWholeFile(c_map_path));
    QVERIFY(c_text.contains(QStringLiteral("const unsigned char map_room_colors[10]")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_map_path);
}

void TestStateExport::testMultiBankExportRawAsmCPngAndRoomBanksTable()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setMapSize(QSize(4, 2));
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    const int bank1 = state.addCharsetBank(QStringLiteral("Dungeon"), 0, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    {
        State::CharsetBuffer buf = state.charset();
        buf[0U] = 0xAAU;
        state.setCharsetBytes(buf.data(), buf.size());
    }
    state.mapAdd();
    state.setMapBankIndex(1, 1);
    state.setMapIndex(0);

    State::ExportProperties props = state.exportProperties();
    props.features = static_cast<uint8_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_TILES
        | State::EXPORT_FEATURE_COLORS);
    props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    props.asmDialect = vchar64::AsmDialect::k64tass;

    // Raw multi-bank export writes `_b0` and `_b1` charset/tiles/colors files.
    const QString raw_base = temp_dir.filePath(QStringLiteral("world.raw"));
    QVERIFY(StateExport::exportProjectAssets(state, raw_base, props, State::EXPORT_FORMAT_RAW).isOk());
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-charset_b0.raw"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-charset_b1.raw"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-tiles_b0.raw"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-tiles_b1.raw"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-colors_b0.raw"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-colors_b1.raw"))));

    // ASM multi-bank export writes per-bank labels plus `_room_banks` and `_map_banks`.
    const QString asm_base = temp_dir.filePath(QStringLiteral("world.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString asm_charset_b1 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("world-charset_b1.asm"))));
    QVERIFY(asm_charset_b1.contains(QStringLiteral("charset_b1")));
    const QString asm_map0 = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("world-map01.asm"))));
    QVERIFY(asm_map0.contains(QStringLiteral("room_banks")));
    const QString asm_map_banks = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("world-map_banks.asm"))));
    QVERIFY(asm_map_banks.contains(QStringLiteral("map_banks")));

    // C multi-bank export compiles cleanly under C17.
    const QString c_base = temp_dir.filePath(QStringLiteral("world.c"));
    QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
    const QString c_map0_path = temp_dir.filePath(QStringLiteral("world-map01.c"));
    const QString c_map0 = QString::fromUtf8(ReadWholeFile(c_map0_path));
    QVERIFY(c_map0.contains(QStringLiteral("room_banks")));
    const QString c_map_banks_path = temp_dir.filePath(QStringLiteral("world-map_banks.c"));
    const QString c_map_banks = QString::fromUtf8(ReadWholeFile(c_map_banks_path));
    QVERIFY(c_map_banks.contains(QStringLiteral("map_banks")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_map0_path);
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_map_banks_path);

    // PNG export writes per-bank tileset sheets `-charset_b0.png` and `-charset_b1.png`.
    const QString png_base = temp_dir.filePath(QStringLiteral("world.png"));
    QVERIFY(state.exportPNG(png_base, /*exportTileset=*/true, /*exportMap=*/true, false, false).isOk());
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-charset_b0.png"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-charset_b1.png"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-map.png"))));
}

void TestStateExport::testWave1RoomBanksCommentSanitization()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    // Crafted bank name attempting both ASM newline injection and C comment breakout.
    const QString hostile_name = QStringLiteral("A*/\nint pwned=1;/*");
    const int bank1 = state.addCharsetBank(hostile_name, 0, nullptr, 0, 1);
    QCOMPARE(bank1, 1);

    State::ExportProperties props = state.exportProperties();
    props.features = static_cast<uint8_t>(State::EXPORT_FEATURE_MAP);
    props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    props.asmDialect = vchar64::AsmDialect::k64tass;

    // ASM export must not emit any injected lines inside `_room_banks`.
    const QString asm_base = temp_dir.filePath(QStringLiteral("hostile.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString asm_map = QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("hostile-map.asm"))));
    const qsizetype asm_rb_pos = asm_map.indexOf(QStringLiteral("_room_banks"));
    QVERIFY(asm_rb_pos >= 0);
    const QStringList asm_rb_lines = asm_map.mid(asm_rb_pos).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    // Header label + exactly 2 room rows (R0 and R1); no extra injected lines.
    QCOMPARE(asm_rb_lines.size(), 3);
    QVERIFY(asm_rb_lines[1].trimmed().startsWith(QStringLiteral(".byte $00")));
    QVERIFY(asm_rb_lines[2].trimmed().startsWith(QStringLiteral(".byte $01")));

    // C export must strip newlines and `*/` / `/*` delimiters so the generated
    // file cannot break out of comments and compiles cleanly under strict C17.
    const QString c_base = temp_dir.filePath(QStringLiteral("hostile.c"));
    QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
    const QString c_map_path = temp_dir.filePath(QStringLiteral("hostile-map.c"));
    const QString c_map = QString::fromUtf8(ReadWholeFile(c_map_path));
    const qsizetype c_rb_pos = c_map.indexOf(QStringLiteral("_room_banks"));
    QVERIFY(c_rb_pos >= 0);
    const QString c_rb_section = c_map.mid(c_rb_pos);
    QVERIFY(!c_rb_section.contains(QStringLiteral("*/int")));
    QVERIFY(!c_rb_section.contains(QStringLiteral("*/\nint")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_map_path);
}

void TestStateExport::testWave2MultiBankCharMaterialsAndTileTagsExport()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 });
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    state.setMaterialPaletteDirect(palette);
    state.setCharMaterial(0, 3U);
    state.setTileTag(5, 0x11U);

    const int bank1 = state.addCharsetBank(QStringLiteral("Underground"), -1, nullptr, -1, -1);
    QCOMPARE(bank1, 1);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
    state.setCharMaterial(0, 9U);
    state.setTileTag(12, 0x22U);

    // Keep Bank 0 active to verify inactive Bank 1 is NOT dropped during export.
    state.setActiveBankIndex(0);
    QCOMPARE(state.getCharMaterialInBank(0, 0), uint8_t { 3U });
    QCOMPARE(state.getCharMaterialInBank(1, 0), uint8_t { 9U });
    QCOMPARE(state.getTileTagInBank(0, 5), uint8_t { 0x11U });
    QCOMPARE(state.getTileTagInBank(1, 12), uint8_t { 0x22U });

    State::ExportProperties props = state.exportProperties();
    props.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHAR_MATERIALS | State::EXPORT_FEATURE_TILE_TAGS);
    props.asmDialect = vchar64::AsmDialect::k64tass;

    // 1. Unbundled RAW writes per-bank `_b0` and `_b1` files with bank-exact sizes and bytes.
    const QString raw_base = temp_dir.filePath(QStringLiteral("meta.raw"));
    QVERIFY(StateExport::exportProjectAssets(state, raw_base, props, State::EXPORT_FORMAT_RAW).isOk());
    const QByteArray mat_b0 = ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-materials_b0.raw")));
    const QByteArray mat_b1 = ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-materials_b1.raw")));
    QCOMPARE(mat_b0.size(), 256);
    QCOMPARE(mat_b1.size(), 256);
    QCOMPARE(static_cast<uint8_t>(mat_b0[0]), uint8_t { 3U });
    QCOMPARE(static_cast<uint8_t>(mat_b1[0]), uint8_t { 9U });

    const QByteArray tags_b0 = ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-tile-tags_b0.raw")));
    const QByteArray tags_b1 = ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-tile-tags_b1.raw")));
    QCOMPARE(tags_b0.size(), 8);
    QCOMPARE(tags_b1.size(), 16);
    QCOMPARE(static_cast<uint8_t>(tags_b0[5]), uint8_t { 0x11U });
    QCOMPARE(static_cast<uint8_t>(tags_b1[12]), uint8_t { 0x22U });

    // 2. Unbundled ASM & C emit per-bank labels and standalone C files compile cleanly.
    const QString asm_base = temp_dir.filePath(QStringLiteral("meta.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
    QVERIFY(QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-materials_b0.asm")))).contains(QStringLiteral("materials_b0")));
    QVERIFY(QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-materials_b1.asm")))).contains(QStringLiteral("materials_b1")));
    QVERIFY(QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-tile-tags_b0.asm")))).contains(QStringLiteral("tile_tags_b0")));
    QVERIFY(QString::fromUtf8(ReadWholeFile(temp_dir.filePath(QStringLiteral("meta-tile-tags_b1.asm")))).contains(QStringLiteral("tile_tags_b1")));

    const QString c_base = temp_dir.filePath(QStringLiteral("meta.c"));
    QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("meta-materials_b0.c")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("meta-materials_b1.c")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("meta-tile-tags_b0.c")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("meta-tile-tags_b1.c")));

    // 3. Bundled single-file ASM & C emit `MAT_*` constants ONCE (Bank 0 only),
    //    contain both banks' arrays, and compile cleanly under strict ISO C17.
    props.bundleSingleFile = true;
    const QString bundled_asm = temp_dir.filePath(QStringLiteral("bundled.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, bundled_asm, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString bundled_asm_text = QString::fromUtf8(ReadWholeFile(bundled_asm));
    QCOMPARE(bundled_asm_text.count(QStringLiteral("MAT_SOLID =")), 1);
    QVERIFY(bundled_asm_text.contains(QStringLiteral("materials_b0")));
    QVERIFY(bundled_asm_text.contains(QStringLiteral("materials_b1")));
    QVERIFY(bundled_asm_text.contains(QStringLiteral("tile_tags_b0")));
    QVERIFY(bundled_asm_text.contains(QStringLiteral("tile_tags_b1")));

    const QString bundled_c = temp_dir.filePath(QStringLiteral("bundled.c"));
    QVERIFY(StateExport::exportProjectAssets(state, bundled_c, props, State::EXPORT_FORMAT_C).isOk());
    const QString bundled_c_text = QString::fromUtf8(ReadWholeFile(bundled_c));
    QCOMPARE(bundled_c_text.count(QStringLiteral("#define MAT_SOLID ")), 1);
    QVERIFY(bundled_c_text.contains(QStringLiteral("materials_b0[256]")));
    QVERIFY(bundled_c_text.contains(QStringLiteral("materials_b1[256]")));
    QVERIFY(bundled_c_text.contains(QStringLiteral("tile_tags_b0[8]")));
    QVERIFY(bundled_c_text.contains(QStringLiteral("tile_tags_b1[16]")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), bundled_c);
}

void TestStateExport::testWave3RoomTableAtomicityLfAndMultiDotBankPaths()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    State::RoomColorOverride room0_colors;
    room0_colors.enabled = true;
    room0_colors.penColors = { 0U, 2U, 3U, 1U, 0U };
    state.setRoomColorOverride(0, 0, room0_colors);

    state.mapAdd();
    const int bank1 = state.addCharsetBank(QStringLiteral("Dungeon"), -1, nullptr, 1, -1);
    QCOMPARE(bank1, 1);
    state.setRoomBankOverride(0, 1, 1);

    // 1. #27 & #28: Multi-dot base filename produces `level.v1.2-charset_b0.asm`,
    //    `level.v1.2-charset_b1.asm`, `level.v1.2-map_banks.asm`, and room-sliced
    //    ASM/C map files contain both `_room_colors` and `_room_banks` with pure LF.
    State::ExportProperties props = state.getExportProperties();
    props.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP);
    props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    props.bundleSingleFile = false;

    const QString asm_base = temp_dir.filePath(QStringLiteral("level.v1.2.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("level.v1.2-charset_b0.asm"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("level.v1.2-charset_b1.asm"))));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("level.v1.2-map_banks.asm"))));

    const QByteArray map01_asm = ReadWholeFile(temp_dir.filePath(QStringLiteral("level.v1.2-map01.asm")));
    QVERIFY(!map01_asm.contains("\r\n"));
    QVERIFY(QString::fromUtf8(map01_asm).contains(QStringLiteral("map01_room_colors")));
    QVERIFY(QString::fromUtf8(map01_asm).contains(QStringLiteral("map01_room_banks")));

    const QString c_base = temp_dir.filePath(QStringLiteral("level.v1.2.c"));
    QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
    const QByteArray map01_c = ReadWholeFile(temp_dir.filePath(QStringLiteral("level.v1.2-map01.c")));
    QVERIFY(!map01_c.contains("\r\n"));
    QVERIFY(QString::fromUtf8(map01_c).contains(QStringLiteral("map01_room_colors")));
    QVERIFY(QString::fromUtf8(map01_c).contains(QStringLiteral("map01_room_banks")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("level.v1.2-map01.c")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), temp_dir.filePath(QStringLiteral("level.v1.2-map_banks.c")));
}

void TestStateExport::testPerBankHeterogeneousExportsRawAsmCAndBankModes()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Build a 3-bank heterogeneous fixture:
    // - Bank 0: Bitmap MC, PER_CHAR, 1x1 Formulaic, 600 chars + char materials
    // - Bank 1: Text MC, PER_CHAR_DEF, 2x2 Arbitrary, 120 tiles, 256 chars + char materials
    // - Bank 2: Bitmap Hi-Res, PER_TILE, 1x1 Formulaic, 300 chars + tileScreenColors + char materials
    // Maps:
    // - Map 0: 40x25 -> Bank 0 (Bitmap PER_CHAR)
    // - Map 1: 16x10 -> Bank 1 (Text PER_CHAR_DEF)
    // - Map 2: 10x8  -> Bank 2 (Bitmap PER_TILE)
    State state;
    {
        State::CharsetBuffer bitmap0_chars = State::makeDefaultCharsetBuffer(600);
        bitmap0_chars[599U * 8U] = 0xAAU;
        State::TileColorsBuffer bitmap0_colors = State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles);
        State::TileScreenColorsBuffer bitmap0_screen = State::makeDefaultTileScreenColorsBuffer(State::kMaxBitmapTiles);
        std::vector<State::MapBuffer> maps { State::MapBuffer(40U * 25U, 0U) };
        std::vector<State::ColorMapBuffer> color_maps { State::ColorMapBuffer(40U * 25U, 2U) };
        std::vector<State::ScreenColorMapBuffer> screen_maps { State::ScreenColorMapBuffer(40U * 25U, 0x35U) };
        screen_maps[0][0U] = 0xE2U;
        QVERIFY(state.assignImportedBuffers(
            bitmap0_chars,
            bitmap0_colors,
            QSize(40, 25),
            std::move(maps),
            std::move(color_maps),
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            std::move(bitmap0_screen),
            std::move(screen_maps)));
    }
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setCharMaterial(599, 4U);

    const int bank1 = state.addCharsetBank(
        QStringLiteral("Gameplay"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    QCOMPARE(bank1, 1);
    state.setActiveBankIndex(1);
    state.setCharColorDirect(10, 0x0CU);
    state.setCharMaterial(10, 2U);

    State::CharsetBuffer bitmap2_chars = State::makeDefaultCharsetBuffer(300);
    bitmap2_chars[299U * 8U] = 0x55U;
    const int bank2 = state.addCharsetBank(
        QStringLiteral("Cutscene"),
        -1,
        &bitmap2_chars,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::FOREGROUND_COLOR_PER_TILE,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2, 2);
    state.setActiveBankIndex(2);
    state.setTileScreenColorDirect(299, 0x94U);
    state.setCharMaterial(299, 1U);

    state.mapAdd();
    state.setMapIndex(1);
    state.setActiveMapSize(QSize(16, 10));
    state.setMapBankIndex(1, 1);
    state.mapAdd();
    state.setMapIndex(2);
    state.setActiveMapSize(QSize(10, 8));
    state.setMapBankIndex(2, 2);

    // Add kerning table using Bank 1's 2x2 width (14px advance width).
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.glyphs.assign(32U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
    kerning.glyphs[5U] = vchar64::GlyphSpacingMetric { 1, 14U, U'W' };
    state.setFontKerningDirect(kerning);

    // Keep Bank 1 (Text 2x2) active during all exports to catch any active-bank leaks.
    state.setActiveBankIndex(1);
    state.setMapIndex(1);

    State::ExportProperties props = state.exportProperties();
    props.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET
        | State::EXPORT_FEATURE_MAP
        | State::EXPORT_FEATURE_COLORS
        | State::EXPORT_FEATURE_TILES
        | State::EXPORT_FEATURE_SCREEN_COLORS
        | State::EXPORT_FEATURE_CHAR_MATERIALS
        | State::EXPORT_FEATURE_KERNING);
    props.bundleSingleFile = false;
    props.asmDialect = vchar64::AsmDialect::k64tass;

    // 1. Byte-count estimators match per-bank lengths.
    QCOMPARE(state.exportCharsetByteCountForBank(0, props), size_t { 600U * 8U });
    QCOMPARE(state.exportCharsetByteCountForBank(1, props), size_t { 256U * 8U });
    QCOMPARE(state.exportCharsetByteCountForBank(2, props), size_t { 300U * 8U });
    QCOMPARE(state.exportTilesByteCountForBank(0), size_t { 600U * 2U });
    QCOMPARE(state.exportTilesByteCountForBank(1), size_t { 120U * 4U });
    QCOMPARE(state.exportTilesByteCountForBank(2), size_t { 300U * 2U });
    QCOMPARE(state.exportTileColorsByteCountForBank(0), size_t { 600U });
    QCOMPARE(state.exportTileColorsByteCountForBank(1), size_t { 120U });
    QCOMPARE(state.exportTileColorsByteCountForBank(2), size_t { 300U });

    // 2. Unbundled RAW export.
    const QString raw_base = temp_dir.filePath(QStringLiteral("mixed.bin"));
    QVERIFY(StateExport::exportProjectAssets(state, raw_base, props, State::EXPORT_FORMAT_RAW).isOk());

    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-charset_b0.bin"))).size(), 600 * 8);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-charset_b1.bin"))).size(), 256 * 8);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-charset_b2.bin"))).size(), 300 * 8);

    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-tiles_b0.bin"))).size(), 600 * 2);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-tiles_b1.bin"))).size(), 120 * 4);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-tiles_b2.bin"))).size(), 300 * 2);

    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-colors_b0.bin"))).size(), 600);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-colors_b1.bin"))).size(), 256);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-colors_b2.bin"))).size(), 300);

    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-materials_b0.bin"))).size(), 600);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-materials_b1.bin"))).size(), 256);
    QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-materials_b2.bin"))).size(), 300);

    // Screen colors: per-map for Bitmap PER_CHAR Map 0, per-bank for Bitmap PER_TILE Bank 2,
    // and NONE for Text Map 1 or non-PER_CHAR Map 2.
    const QByteArray map0_screen_raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-screen-colors01.bin")));
    QCOMPARE(map0_screen_raw.size(), 40 * 25);
    QCOMPARE(static_cast<uint8_t>(map0_screen_raw[0]), uint8_t { 0xE2U });
    const QByteArray bank2_screen_raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-screen-colors_b2.bin")));
    QCOMPARE(bank2_screen_raw.size(), 300);
    QCOMPARE(static_cast<uint8_t>(bank2_screen_raw[299]), uint8_t { 0x94U });
    QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("mixed-screen-colors02.bin"))));
    QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("mixed-screen-colors03.bin"))));
    QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("mixed-screen-colors_b0.bin"))));
    QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("mixed-screen-colors_b1.bin"))));

    // Kerning raw byte count matches State::exportKerningByteCount() and preserves 2x2 dimensions
    // regardless of whether Bank 1 (2x2) or Bank 0 (1x1) is active during export.
    const QByteArray kern_raw = ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-kerning.bin")));
    QCOMPARE(static_cast<size_t>(kern_raw.size()), state.exportKerningByteCount());
    QVERIFY(kern_raw.size() >= 8);
    QCOMPARE(static_cast<uint8_t>(kern_raw[6]), uint8_t { 2U });
    QCOMPARE(static_cast<uint8_t>(kern_raw[7]), uint8_t { 2U });
    {
        state.setActiveBankIndex(0);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(static_cast<size_t>(kern_raw.size()), state.exportKerningByteCount());
        State::ExportProperties kern_only = props;
        kern_only.features = State::EXPORT_FEATURE_KERNING;
        const QString kern_b0_base = temp_dir.filePath(QStringLiteral("mixed_b0.bin"));
        QVERIFY(StateExport::exportProjectAssets(state, kern_b0_base, kern_only, State::EXPORT_FORMAT_RAW).isOk());
        const QByteArray kern_raw_from_b0 = ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed_b0-kerning.bin")));
        QCOMPARE(kern_raw_from_b0, kern_raw);
        state.setActiveBankIndex(1);
    }

    // 3. Unbundled ASM & C exports emit `bank_modes` alongside `map_banks`.
    const QString asm_base = temp_dir.filePath(QStringLiteral("mixed.asm"));
    QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
    const QString asm_bank_modes = QString::fromUtf8(
        ReadWholeFile(temp_dir.filePath(QStringLiteral("mixed-map_bank_modes.asm"))));
    QVERIFY(asm_bank_modes.contains(QStringLiteral("bank_modes")));
    QVERIFY(asm_bank_modes.contains(QStringLiteral("$04,$01,$03")));
    QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("mixed-map_banks.asm"))));

    const QString c_base = temp_dir.filePath(QStringLiteral("mixed.c"));
    QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
    const QString c_bank_modes_path = temp_dir.filePath(QStringLiteral("mixed-map_bank_modes.c"));
    const QString c_bank_modes = QString::fromUtf8(ReadWholeFile(c_bank_modes_path));
    QVERIFY(c_bank_modes.contains(QStringLiteral("bank_modes")));
    QVERIFY(c_bank_modes.contains(QStringLiteral("0x04, 0x01, 0x03")));

    const QString c17_compiler = FindC17Compiler();
    VerifyC17SyntaxWithHostCompiler(c17_compiler, c_bank_modes_path);
    VerifyC17SyntaxWithHostCompiler(c17_compiler, temp_dir.filePath(QStringLiteral("mixed-map_banks.c")));
    VerifyC17SyntaxWithHostCompiler(c17_compiler, temp_dir.filePath(QStringLiteral("mixed-screen-colors01.c")));
    VerifyC17SyntaxWithHostCompiler(c17_compiler, temp_dir.filePath(QStringLiteral("mixed-screen-colors_b2.c")));

    // 4. Single-file bundled C & ASM exports contain `bank_modes` and compile cleanly under strict C17.
    State::ExportProperties bundled_props = props;
    bundled_props.bundleSingleFile = true;
    const QString bundled_c = temp_dir.filePath(QStringLiteral("mixed_bundle.c"));
    QVERIFY(StateExport::exportProjectAssets(state, bundled_c, bundled_props, State::EXPORT_FORMAT_C).isOk());
    const QString bundled_c_text = QString::fromUtf8(ReadWholeFile(bundled_c));
    QVERIFY(bundled_c_text.contains(QStringLiteral("bank_modes")));
    QVERIFY(bundled_c_text.contains(QStringLiteral("screen_colors01")));
    QVERIFY(bundled_c_text.contains(QStringLiteral("screen_colors_b2")));
    VerifyC17SyntaxWithHostCompiler(c17_compiler, bundled_c);

    // 5. Homogeneous multi-bank project MUST omit `bank_modes`.
    {
        State homogeneous;
        homogeneous.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
        homogeneous.addCharsetBank(
            QStringLiteral("Bank1"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_MULTICOLOR,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        State::ExportProperties homo_props = homogeneous.exportProperties();
        homo_props.features = State::EXPORT_FEATURE_MAP;
        homo_props.bundleSingleFile = false;
        const QString homo_asm = temp_dir.filePath(QStringLiteral("homo.asm"));
        QVERIFY(StateExport::exportProjectAssets(homogeneous, homo_asm, homo_props, State::EXPORT_FORMAT_ASM).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("homo-map_bank_modes.asm"))));
    }

    // 6. Single-bank Bitmap project preserves legacy single-bank screen-color filenames verbatim.
    {
        State single_bitmap;
        single_bitmap.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        single_bitmap.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        single_bitmap.setMapSize(QSize(4, 3));
        State::ExportProperties solo_props = single_bitmap.exportProperties();
        solo_props.features = State::EXPORT_FEATURE_SCREEN_COLORS;
        const QString solo_raw = temp_dir.filePath(QStringLiteral("solo.bin"));
        QVERIFY(StateExport::exportProjectAssets(single_bitmap, solo_raw, solo_props, State::EXPORT_FORMAT_RAW).isOk());
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("solo-screen-colors.bin"))).size(), 12);
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("solo-screen-colors_b0.bin"))));
    }
}

void TestStateExport::testSingleBankNonBitmapSkipsScreenColorsUnbundledAndBundled()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const std::array<std::pair<State::CharacterMode, State::ForegroundColorMode>, 3> non_bitmap_cases { {
        { State::CHARACTER_MODE_HIRES, State::FOREGROUND_COLOR_PER_TILE },
        { State::CHARACTER_MODE_MULTICOLOR, State::FOREGROUND_COLOR_PER_CHAR_DEF },
        { State::CHARACTER_MODE_EXTENDED_COLOR, State::FOREGROUND_COLOR_PER_CHAR },
    } };

    const QString c17_compiler = FindC17Compiler();
    for (size_t case_index = 0U; case_index < non_bitmap_cases.size(); ++case_index) {
        State state;
        state.setCharacterModeDirect(non_bitmap_cases[case_index].first);
        state.setForegroundColorModeDirect(non_bitmap_cases[case_index].second);
        state.setMapSize(QSize(4, 3));
        QCOMPARE(state.exportScreenColorsByteCount(), size_t { 0U });

        State::ExportProperties props = state.exportProperties();
        props.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_SCREEN_COLORS);
        props.bundleSingleFile = false;

        const QString prefix = QStringLiteral("text_case%1").arg(case_index);
        const QString raw_base = temp_dir.filePath(prefix + QStringLiteral(".bin"));
        QVERIFY(StateExport::exportProjectAssets(state, raw_base, props, State::EXPORT_FORMAT_RAW).isOk());
        QVERIFY(QFileInfo::exists(State::filenameFixSuffix(raw_base, State::EXPORT_FEATURE_CHARSET)));
        QVERIFY(!QFileInfo::exists(State::filenameFixSuffix(raw_base, State::EXPORT_FEATURE_SCREEN_COLORS)));

        const QString prg_base = temp_dir.filePath(prefix + QStringLiteral(".prg"));
        QVERIFY(StateExport::exportProjectAssets(state, prg_base, props, State::EXPORT_FORMAT_PRG).isOk());
        QVERIFY(!QFileInfo::exists(State::filenameFixSuffix(prg_base, State::EXPORT_FEATURE_SCREEN_COLORS)));

        const QString asm_base = temp_dir.filePath(prefix + QStringLiteral(".asm"));
        QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
        QVERIFY(!QFileInfo::exists(State::filenameFixSuffix(asm_base, State::EXPORT_FEATURE_SCREEN_COLORS)));

        const QString c_base = temp_dir.filePath(prefix + QStringLiteral(".c"));
        QVERIFY(StateExport::exportProjectAssets(state, c_base, props, State::EXPORT_FORMAT_C).isOk());
        QVERIFY(!QFileInfo::exists(State::filenameFixSuffix(c_base, State::EXPORT_FEATURE_SCREEN_COLORS)));

        // Single-file bundled ASM & C must omit any bogus `screen_colors` section.
        props.bundleSingleFile = true;
        const QString bundled_asm = temp_dir.filePath(prefix + QStringLiteral("_bundle.asm"));
        QVERIFY(StateExport::exportProjectAssets(state, bundled_asm, props, State::EXPORT_FORMAT_ASM).isOk());
        const QString bundled_asm_text = QString::fromUtf8(ReadWholeFile(bundled_asm));
        QVERIFY(bundled_asm_text.contains(QStringLiteral("charset")));
        QVERIFY(!bundled_asm_text.contains(QStringLiteral("screen_colors")));

        const QString bundled_c = temp_dir.filePath(prefix + QStringLiteral("_bundle.c"));
        QVERIFY(StateExport::exportProjectAssets(state, bundled_c, props, State::EXPORT_FORMAT_C).isOk());
        const QString bundled_c_text = QString::fromUtf8(ReadWholeFile(bundled_c));
        QVERIFY(bundled_c_text.contains(QStringLiteral("charset")));
        QVERIFY(!bundled_c_text.contains(QStringLiteral("screen_colors")));
        VerifyC17SyntaxWithHostCompiler(c17_compiler, bundled_c);
    }
}

void TestStateExport::testRoomSlicedDirectStreamAndDialectIndentation()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 11U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 12U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    State::RoomColorOverride room1_colors;
    room1_colors.enabled = true;
    room1_colors.penColors = { 2U, 4U, 5U, 7U, 8U };
    state.setRoomColorOverrideDirect(0, 1, room1_colors);

    const int bank1 = state.addCharsetBank(QStringLiteral("Cavern"), 0, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    state.setRoomBankOverride(0, 1, 1);

    const QString c17_compiler = FindC17Compiler();

    // 1. 64tass 8-bit room-sliced ASM: `.byte ` starts at column 0 (no hardcoded 4-space prefix),
    //    pure LF, and both room tables appear after `MAP_COUNT`.
    {
        State::ExportProperties props = state.exportProperties();
        props.features = State::EXPORT_FEATURE_MAP;
        props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
        props.mapWidth = State::MapExportWidth::k8Bit;
        props.rleCompressMap = false;
        props.asmDialect = vchar64::AsmDialect::k64tass;

        const QString asm_base = temp_dir.filePath(QStringLiteral("tass_room.asm"));
        QVERIFY(StateExport::exportProjectAssets(state, asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
        const QByteArray raw = ReadWholeFile(State::filenameFixSuffix(asm_base, State::EXPORT_FEATURE_MAP));
        QVERIFY(!raw.contains("\r\n"));
        const QString text = QString::fromUtf8(raw);
        const qsizetype count_pos = text.indexOf(QStringLiteral("MAP_COUNT ="));
        const qsizetype rcol_pos = text.indexOf(QStringLiteral("map_room_colors"));
        const qsizetype rbnk_pos = text.indexOf(QStringLiteral("map_room_banks"));
        QVERIFY(count_pos > 0);
        QVERIFY(rcol_pos > count_pos);
        QVERIFY(rbnk_pos > rcol_pos);
        QVERIFY(text.contains(QStringLiteral("\n.byte $00, $0b, $0c, $01, $06 ; R0\n")));
        QVERIFY(text.contains(QStringLiteral("\n.byte $02, $04, $05, $07, $08 ; R1\n")));
        QVERIFY(text.contains(QStringLiteral("\n.byte $00 ; R0 (Bank 0)\n")));
        QVERIFY(text.contains(QStringLiteral("\n.byte $01 ; R1 (Cavern)\n")));
        QVERIFY(!text.contains(QStringLiteral("\n    .byte ")));
    }

    // 2. DASM 16-bit room-sliced ASM: single 4-space indent from `spec.byteDirective` (`"    dc.b "`),
    //    never double-indented `"        dc.b "`.
    {
        State::ExportProperties props = state.exportProperties();
        props.features = State::EXPORT_FEATURE_MAP;
        props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
        props.mapWidth = State::MapExportWidth::k16Bit;
        props.rleCompressMap = false;
        props.asmDialect = vchar64::AsmDialect::kDasm;

        const QString dasm_base = temp_dir.filePath(QStringLiteral("dasm_room16.asm"));
        QVERIFY(StateExport::exportProjectAssets(state, dasm_base, props, State::EXPORT_FORMAT_ASM).isOk());
        const QByteArray raw = ReadWholeFile(State::filenameFixSuffix(dasm_base, State::EXPORT_FEATURE_MAP));
        QVERIFY(!raw.contains("\r\n"));
        const QString text = QString::fromUtf8(raw);
        QVERIFY(text.contains(QStringLiteral("map_room_colors:")));
        QVERIFY(text.contains(QStringLiteral("map_room_banks:")));
        QVERIFY(text.contains(QStringLiteral("\n    dc.b $00, $0b, $0c, $01, $06 ; R0\n")));
        QVERIFY(text.contains(QStringLiteral("\n    dc.b $01 ; R1 (Cavern)\n")));
        QVERIFY(!text.contains(QStringLiteral("        dc.b ")));

        const QString c16_base = temp_dir.filePath(QStringLiteral("room16.c"));
        QVERIFY(StateExport::exportProjectAssets(state, c16_base, props, State::EXPORT_FORMAT_C).isOk());
        const QString c16_map_path = State::filenameFixSuffix(c16_base, State::EXPORT_FEATURE_MAP);
        const QByteArray c16_raw = ReadWholeFile(c16_map_path);
        QVERIFY(!c16_raw.contains("\r\n"));
        const QString c16_text = QString::fromUtf8(c16_raw);
        QVERIFY(c16_text.contains(QStringLiteral("map_room_colors[10]")));
        QVERIFY(c16_text.contains(QStringLiteral("map_room_banks[2]")));
        VerifyC17SyntaxWithHostCompiler(c17_compiler, c16_map_path);
    }

    // 3. RLE-compressed room-sliced ASM & C stream room tables into the same atomic QSaveFile.
    {
        State::ExportProperties props = state.exportProperties();
        props.features = State::EXPORT_FEATURE_MAP;
        props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
        props.mapWidth = State::MapExportWidth::k8Bit;
        props.rleCompressMap = true;
        props.asmDialect = vchar64::AsmDialect::k64tass;

        const QString rle_asm_base = temp_dir.filePath(QStringLiteral("rle_room.asm"));
        QVERIFY(StateExport::exportProjectAssets(state, rle_asm_base, props, State::EXPORT_FORMAT_ASM).isOk());
        const QByteArray rle_asm_raw = ReadWholeFile(State::filenameFixSuffix(rle_asm_base, State::EXPORT_FEATURE_MAP));
        QVERIFY(!rle_asm_raw.contains("\r\n"));
        const QString rle_asm_text = QString::fromUtf8(rle_asm_raw);
        QVERIFY(rle_asm_text.contains(QStringLiteral("map_room_colors")));
        QVERIFY(rle_asm_text.contains(QStringLiteral("map_room_banks")));

        const QString rle_c_base = temp_dir.filePath(QStringLiteral("rle_room.c"));
        QVERIFY(StateExport::exportProjectAssets(state, rle_c_base, props, State::EXPORT_FORMAT_C).isOk());
        const QString rle_c_map_path = State::filenameFixSuffix(rle_c_base, State::EXPORT_FEATURE_MAP);
        const QByteArray rle_c_raw = ReadWholeFile(rle_c_map_path);
        QVERIFY(!rle_c_raw.contains("\r\n"));
        const QString rle_c_text = QString::fromUtf8(rle_c_raw);
        QVERIFY(rle_c_text.contains(QStringLiteral("map_room_colors[10]")));
        QVERIFY(rle_c_text.contains(QStringLiteral("map_room_banks[2]")));
        VerifyC17SyntaxWithHostCompiler(c17_compiler, rle_c_map_path);
    }
}

QTEST_GUILESS_MAIN(TestStateExport)
#include "tst_stateexport.moc"
