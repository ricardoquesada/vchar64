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

// Headless QTest suite verifying State, QUndoCommand subclasses, and
// vchar64_core services.
//
// Covers Hi-Res and Multicolor pixel painting and merging, interleaved vs.
// contiguous multi-char tile transforms (clear, flip, shift, rotate, invert),
// cross-width clipboard paste clipping, 1024x1024 iterative flood-fill stack
// safety and bounded undo patches, Colodore palette masking and runtime
// QT_TR_NOOP translation, TileAtlasCache dirty-bitset invalidation,
// DocumentImageRenderer selective PNG composition, ClipboardCodec adversarial
// wire validation, ActiveDocumentRelay signal isolation, and FileUtils
// path-prefix checks.

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QRgb>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTranslator>
#include <QUndoStack>
#include <QUrl>
#include <QVariant>
#include <QtGlobal>
#include <QtTest>

#include "commands.h"
#include "core/animation.h"
#include "core/assetoptimizer.h"
#include "core/binaryio.h"
#include "core/charsetimagecache.h"
#include "core/clipboardcodec.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/gridselection.h"
#include "core/hardwareprofile.h"
#include "core/indexformat.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "core/tileatlascache.h"
#include "fileutils.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "ui/activedocumentrelay.h"
#include "utils.h"

namespace {

// In-memory QTranslator fixture verifying runtime QT_TR_NOOP lookup in
// Palette::colorName.
class StubSpanishTranslator final : public QTranslator {
public:
    [[nodiscard]] bool isEmpty() const override
    {
        return false;
    }

    [[nodiscard]] QString translate(
        const char* context,
        const char* source_text,
        const char* disambiguation,
        int plural_count) const override
    {
        Q_UNUSED(disambiguation);
        Q_UNUSED(plural_count);
        if (context != nullptr && source_text != nullptr
            && std::strcmp(context, "Palette") == 0
            && std::strcmp(source_text, "Black") == 0) {
            return QStringLiteral("Negro");
        }
        return { };
    }
};

} // namespace

class TestStateAndCommands : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void testPaintTileCommandHiResAndMerge();
    void testPaintTileCommandMulticolorBitPairs();
    void testClearTileCommandInterleavedAndContiguous();
    void testPasteCommandUndoPreservesTileColorsAndSignals();
    void testPasteCommandCrossWidthMapStrideAndClipping();
    void testCutCommandCharsTilesAndMapUndoRedo();
    void testFlipTileHorizontallyHiResVsMulticolor();
    void testFlipTileVerticallySingleAndMultiChar();
    void testShiftTileLeftAndRightHiResAndMulticolor();
    void testShiftTileUpAndDownMultiChar();
    void testRotateTileSquareHiResUndoRedo();
    void testRotateTileDisabledOnNonSquareAndMulticolorNoOp();
    void testInvertTileCommand();
    void testPaintMapCommandMergeAndBoundedPatch();
    void testFloodFill1024x1024StackSafety();
    void testFloodFillPreservesObstacleWallsOnUndo();
    void testFloodFillNegativeOobAndSameTileNoOp();
    void testClearMapCommandUndoRedo();
    void testResizeMapCommandGrowShrinkAndBounds();
    void testSetTilePropertiesCommandUndoRedo();
    void testSetExportPropertiesCommandEquality();
    void testSetColorMulticolorAndForegroundModeCommands();
    void testPaletteColodoreOobMaskingAndRuntimeTr();
    void testTileAtlasCacheDirtyTrackingAndFullInvalidation();
    void testCharsetImageCacheRebuildTriggersAndRendererParity();
    void testFormatIndexDecHex();
    void testDocumentImageRendererAndExportPngSelectiveFlags();
    void testClipboardCodecRoundTripAndAdversarialRejection();
    void testActiveDocumentRelayIsolationAndLifecycle();
    void testFileUtilsPathBoundaryAndReplaceExtension();
    void testFileUtilsClassifyDroppedFiles();
    void testEcmPenBackground3AndStateLifecycle();
    void testSetCharacterModeAndMulticolorUndoFromEcm();
    void testEcmGlyphAliasingAndWriteTilePixelPenBgClearing();
    void testEcmBankWrap63To64AcrossCopyPasteClearRotateAndShift();
    void testEcmSelfAliasedTileGuardAndInvertDeduplication();
    void testTileAtlasCacheEcmCrossBankDirtyAndContextInvalidation();
    void testDocumentImageRendererAndCharsetCacheEcm();
    void testActiveDocumentRelayCharacterModeChanged();
    void testMultiMapNavigationInvariantsAndCopyReset();
    void testAddDuplicateAndDeleteMapCommandsUndoRedo();
    void testMultiMapCapacityLimits255And64MiB();
    void testCrossMapUndoRedoAndPaintMapMergeGuard();
    void testSetMapSizeCommandMultiMapUndoRedo();
    void testDocumentImageRendererAndExportPngMultiMap();
    void testColorMapsMultiMapLifecycleAndValidation();
    void testSetMapSizeCommandColorMapGrowthAndShrink();
    void testMapPaintFillAndClearDeterministicPenRedo();
    void testPaintColorMapCommandRectangularAndCrossMapUndoRedo();
    void testTileAtlasCachePerCharLayersAndGlobalFgIsolation();
    void testDocumentImageRendererPerCharHiResMulticolorAndEcm();
    void testFillMapRectCommandUndoRedoAndMultiMap();
    void testTileLayoutModeTransitionsAndSetTilePropertiesUndoRedo();
    void testSetTileCharCommandCoalescingAndReverseUndo();
    void testAddDuplicateAndDeleteTileCommandsUndoRedo();
    void testDetachSharedTileCharsCommandHiResAndEcm();
    void testArbitrarySharedGlyphInvariantsCutClearInvertAndSetCharIndex();
    void testMap16BitOperations256To1023();
    void testTileAtlasCache1024TilesAndReverseCharInvalidation();
    void testBitmapModePredicatesCapacityAndColorPlanes();
    void testBitmapPenColorsAndScreenColorMapMutations();
    void testBitmapModeSwitchAnd16BitTileCommandsUndoRedo();
    void testDocumentImageRendererAndTileAtlasCacheBitmapModes();
    void testSmallBitmapToTextAndEcmNormalizesBuffersAndUndoRestoresLosslessly();
    void testInterleavedMaxCeiling255EnforcementAndRoundTrip();
    void testScreenColorMapPaintMaskedNibblesSingleCommandUndoRedo();
    void testFillMapRectIncrementalUndoRedoAndWrap();
    void testInsertDeleteMapRowColumnMultiMapUndoRedo();
    void testMoveMapCommandUndoRedoAndColorPlanes();
    void testRenameMapUndoRedoMoveAndDelete();
    void testPasteTileReferencesOnlyPreservesCharsetPixels();
    void test32x32ArbitraryTilesAndCommandsUndoRedo();
    void testFormulaicOverflowTileShiftUndoRedo();
    void testEcmHasAliasedSubCharsAbove8x8();
    void testTileAtlasCacheMemoryCapsAndNoAllocSync();
    void testDocumentImageRenderer64BitOverflowGuard();
    void testPerCharDefColorBuffersUndoAndMixedMulticolorSubChars();
    void testShiftTileLeftAndRightPerCharDefMixedFocusUndo();
    void testPerCharDefRenderersAndTileAtlasCacheInvalidation();
    void testCharMaterialsTileTagsAndTileNamesCommandsLifecycle();
    void testUtilsAsciiToScreenCodeC64AndAtari();
    void testFileUtilsSessionRestoreFiltering();
    void testSparsePaintMapDiagonalAndSelfOverlapUndoRedo();
    void testArbitraryPerTileSharedCharMulticolorEditing();
    void testPasteTilesEmptyCharsetAndMap16BitClamping();
    void testCharsetImageCacheIncrementalInvalidationAndTileTableRevision();
    void testGridSelectionDragShiftAndEdgeClamping();
    void testSetColorCommandPinsDefaultTileIndexForUndoRedo();
    void testCanRotateTileRejectsPartialFormulaicTiles();
    void testGetTileIndexFromCharIndexClampsFormulaicOverflow();
    void testCopyStateClearsUndoStack();
    void testTileAtlasCacheSyncsOverlappingFormulaicInterleaves();
    void testSetForegroundColorModeNoOpLeavesUndoClean();
    void testModifyMapRowColSliceUndoRedoMultiMapBitmap();
    void testPaletteGetColorForPenModesOpenFileDispatchAndSignalBatching();
    void testReplaceCharsetCommandPreservesMetadataAndUndoRedo();
    void testHeterogeneousMapInsertDeleteSwitchAndRender();
    void testDirectTileTableAndActiveMapMutators();
    void testHeterogeneousMapRowColInsertDeleteUndoAndEntities();
    void testTextToBitmapSwitchHeterogeneousMaps();
    void testMapColorOverrideCommandsMulticolorGatingAndRenderer();
    void testOpenFilePreservesAtariKeymapAndAssignImportedResetsTier3();
    void testCharInsertDelete1x1TileMetadataAndSnapshotMapsOptimization();
    void testFormulaicSheetLayoutPersistenceOptimizerAndClipboard();
    void testFormulaSheetToBitmapModeConversionPersistenceAndUndo();
    void testReplaceTilesetBoundsLazyEmptyAndMetadataClampUndo();
    void testSwapTilesAnimationsAndFormulaicEcmConsistency();
    void testSwapCharsAnimationsAndKerningRemap();
    void testTileInsertRemoveTerrainAndAnimationRemapUndo();
    void testHardwarePlatformAndKeyMapUndoKeyboardMapping();
    void testCropMapCrossMapUndoRedoPinning();
    void testTileTransformAndPaintCommandsDeterministicRedo();
    void testSetColorForPenForCharStorageAndUndoOutsidePerCharDef();
    void testWave3BitmapToTextCleanupNoexceptRelayAndUtilities();
    void testPonytailAuditWave2StateFixes();
    void testPerRoomColorOverridesUndoAndMapLifecycle();
    void testCharsetBanksCascadeUndoBitmapFlattenAndMetadata();
    void testWave1MultiBankTerrainMapEditsDuplicateAndImport();
    void testWave2BitmapFlattenSwapTilesRoomColorTransformsAndPngPaths();
    void testWave3StateRoomsFormulaSheetBanksKeymapAndAtlasCache();
    void testWave4CoreDefensiveInvariants();
    void testCharSlotShiftAndSwapInNonDividing1x1SheetLayout();
    void testMultiBankTileEditsPreserveFontKerning();
    void testAuditWave6DeleteBankClampingAndFillMapCoordRelease();
    void testPonytailAuditCoreStateCacheAndRoomOverrideRegressions();
    void testPerBankSparseScreenColorMapsLifecycleAndAsanSafety();
    void testPerBankQueriesSwitchingSignalsAndNoFlattening();
    void testRoomBankCompatibilityPruningCellClampingAndDeleteBank();
    void testMapCellClampingAndKerningWidthAcrossHeterogeneousBanks();
    void testPerBankCommandsUndoRedoIsolation();
    void testRoomOverridePruneBeforeClampOnModeSwitchAndReplaceTileset();
    void testDocumentImageRendererTileAtlasAndCharsetCacheCrossBankIsolation();
    void testInterleavedFormulaicOverflowCharMapsToContainingTile();
    void testWave1ACoreStateAndCommandRegressions();
};

void TestStateAndCommands::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);

    State state;
    QCOMPARE(state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::TILE_COLORS_BUFFER_SIZE));
    for (const uint8_t color : state.tileColors()) {
        QCOMPARE(color, static_cast<uint8_t>(State::TILE_COLORS_DEFAULT));
    }
    QVERIFY(state.getUndoStack() != nullptr);
    QCOMPARE(state.getUndoStack()->undoLimit(), State::kDefaultUndoLimit);
    QCOMPARE(State::kDefaultUndoLimit, 128);
    QVERIFY(state.getUndoStack()->isClean());
    QVERIFY(!state.isModified());
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.maps().size(), static_cast<size_t>(1));
    QCOMPARE(state.map(), state.mapAt(0));
    QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
    QCOMPARE(state.colorMap().size(), static_cast<size_t>(1000));
    QCOMPARE(state.colorMap(), state.colorMapAt(0));
    for (const uint8_t color : state.colorMap()) {
        QCOMPARE(color, static_cast<uint8_t>(State::TILE_COLORS_DEFAULT));
    }
    QVERIFY(state.canAddMap());
}

void TestStateAndCommands::testPaintTileCommandHiResAndMerge()
{
    State state;
    state.resetCharsetBuffer();
    state.clearUndoStack();
    const State::CharsetBuffer original_charset = state.charset();

    // Two mergeable strokes with identical tileIndex & pen coalesce into 1 command.
    state.tilePaint(3, QPoint(0, 0), State::PEN_FOREGROUND, true);
    state.tilePaint(3, QPoint(7, 0), State::PEN_FOREGROUND, true);
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.charset()[3U * 8U + 0U], static_cast<uint8_t>(0x81U));

    // Non-mergeable stroke with different pen pushes a second command.
    state.tilePaint(3, QPoint(0, 0), State::PEN_BACKGROUND, false);
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(state.charset()[3U * 8U + 0U], static_cast<uint8_t>(0x01U));

    state.undo();
    QCOMPARE(state.charset()[3U * 8U + 0U], static_cast<uint8_t>(0x81U));

    state.undo();
    QCOMPARE(state.charset(), original_charset);
    QVERIFY(state.getUndoStack()->isClean());
    QVERIFY(!state.isModified());
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.maps().size(), static_cast<size_t>(1));
    QCOMPARE(state.map(), state.mapAt(0));
    QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
    QCOMPARE(state.colorMap().size(), static_cast<size_t>(1000));
    QCOMPARE(state.colorMap(), state.colorMapAt(0));
    for (const uint8_t color : state.colorMap()) {
        QCOMPARE(color, static_cast<uint8_t>(State::TILE_COLORS_DEFAULT));
    }
    QVERIFY(state.canAddMap());
}

void TestStateAndCommands::testPaintTileCommandMulticolorBitPairs()
{
    State state;
    state.resetCharsetBuffer();
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    state.setMulticolorModeDirect(true);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_FOREGROUND, 10U); // >= 8 -> VIC-II 4x8 multicolor mode
    state.clearUndoStack();

    const State::CharsetBuffer original_charset = state.charset();
    QVERIFY(state.shouldBeDisplayedInMulticolor2(1));

    // Paint top-left char of 2x2 tile 1 (char index 4), row 0, double-width pixel pairs x = 0, 2, 4, 6:
    // BG (00), FG (11), MC1 (01), MC2 (10) => 0b00'11'01'10 (0x36).
    state.tilePaint(1, QPoint(0, 0), State::PEN_BACKGROUND, false);
    state.tilePaint(1, QPoint(2, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(1, QPoint(4, 0), State::PEN_MULTICOLOR1, false);
    state.tilePaint(1, QPoint(6, 0), State::PEN_MULTICOLOR2, false);
    // Also paint bottom-right quadrant of 2x2 tile 1 (x=10 -> right char col 1, y=10 -> bottom char row 2).
    state.tilePaint(1, QPoint(10, 10), State::PEN_FOREGROUND, false);

    const size_t top_left_char_base = static_cast<size_t>(state.getCharIndexFromTileIndex(1)) * 8U;
    QCOMPARE(state.charset()[top_left_char_base], static_cast<uint8_t>(0x36U));
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), static_cast<int>(State::PEN_BACKGROUND));
    QCOMPARE(state.tileGetPen(1, QPoint(2, 0)), static_cast<int>(State::PEN_FOREGROUND));
    QCOMPARE(state.tileGetPen(1, QPoint(4, 0)), static_cast<int>(State::PEN_MULTICOLOR1));
    QCOMPARE(state.tileGetPen(1, QPoint(6, 0)), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(state.tileGetPen(1, QPoint(10, 10)), static_cast<int>(State::PEN_FOREGROUND));

    const State::CharsetBuffer painted_charset = state.charset();
    while (state.getUndoStack()->canUndo()) {
        state.undo();
    }
    QCOMPARE(state.charset(), original_charset);

    while (state.getUndoStack()->canRedo()) {
        state.redo();
    }
    QCOMPARE(state.charset(), painted_charset);
}

void TestStateAndCommands::testClearTileCommandInterleavedAndContiguous()
{
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seeded.size(); ++i) {
        seeded[i] = static_cast<uint8_t>((i & 0xFFU) ^ 0x5AU);
    }

    // (A) Contiguous 2x2 tiles (interleaved = 1): tile 2 owns chars 8, 9, 10, 11.
    {
        State state;
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        state.clearUndoStack();

        state.tileClear(2);
        for (int char_index = 0; char_index < 256; ++char_index) {
            const bool owned = (char_index >= 8 && char_index <= 11);
            for (size_t row = 0; row < 8U; ++row) {
                const size_t byte_index = static_cast<size_t>(char_index) * 8U + row;
                QCOMPARE(state.charset()[byte_index], owned ? static_cast<uint8_t>(0U) : seeded[byte_index]);
            }
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);
    }

    // (B) Interleaved 2x2 tiles (interleaved = 64): tile 2 owns chars 2, 66, 130, 194.
    {
        State state;
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 64 }));
        state.clearUndoStack();

        state.tileClear(2);
        for (int char_index = 0; char_index < 256; ++char_index) {
            const bool owned = (char_index == 2 || char_index == 66 || char_index == 130 || char_index == 194);
            for (size_t row = 0; row < 8U; ++row) {
                const size_t byte_index = static_cast<size_t>(char_index) * 8U + row;
                QCOMPARE(state.charset()[byte_index], owned ? static_cast<uint8_t>(0U) : seeded[byte_index]);
            }
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);
    }
}

void TestStateAndCommands::testPasteCommandUndoPreservesTileColorsAndSignals()
{
    State state;
    state.resetCharsetBuffer();
    state.setMulticolorModeDirect(true);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::TileColorsBuffer initial_colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < initial_colors.size(); ++i) {
        initial_colors[i] = static_cast<uint8_t>((i % 15U) + 1U); // Strictly 1..15 (never 0 / Black!)
    }
    initial_colors[5] = 6U; // < 8 -> Hi-Res on active tile 5
    state.setTileColorsDirect(initial_colors.data(), initial_colors.size());
    state.setTileIndex(5);
    state.clearUndoStack();

    const State::CharsetBuffer initial_charset = state.charset();
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(5));

    State::CharsetBuffer source_charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0xAAU });
    State::TileColorsBuffer source_colors = initial_colors;
    source_colors[0] = 14U; // >= 8 -> Multicolor when pasted onto tile 5!

    ClipboardPayload payload { };
    payload.offset = 0;
    payload.blockSize = 1;
    payload.skip = 0;
    payload.count = 1;
    payload.type = State::CopyRange::TILES;
    payload.tileProperties = { QSize(1, 1), 1 };
    payload.charset = source_charset;
    payload.tileColors = source_colors;

    QSignalSpy spy_charset(&state, &State::charsetUpdated);
    QSignalSpy spy_color(&state, &State::colorPropertiesUpdated);
    QSignalSpy spy_multicolor(&state, &State::multicolorModeToggled);
    QSignalSpy spy_contents(&state, &State::contentsChanged);

    state.paste(5, payload);
    QCOMPARE(state.tileColors()[5], static_cast<uint8_t>(14U));
    QVERIFY(state.shouldBeDisplayedInMulticolor2(5));
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), true);

    spy_charset.clear();
    spy_color.clear();
    spy_contents.clear();

    // Undo MUST restore all 256 tile colors bit-identically (fixing Defect C3 black wipeout!).
    state.undo();
    QCOMPARE(state.charset(), initial_charset);
    QCOMPARE(state.tileColors(), initial_colors);
    for (const uint8_t color : state.tileColors()) {
        QVERIFY(color != 0U);
    }
    QVERIFY(spy_charset.count() >= 1);
    QVERIFY(spy_color.count() >= 1);
    QCOMPARE(spy_color.first().at(0).toInt(), static_cast<int>(State::PEN_FOREGROUND));
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), false);
    QVERIFY(spy_contents.count() >= 1);

    // 10x undo/redo cycles preserve exact sizes and values without std::back_inserter growth.
    for (int cycle = 0; cycle < 10; ++cycle) {
        state.redo();
        QCOMPARE(state.tileColors()[5], static_cast<uint8_t>(14U));
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::TILE_COLORS_BUFFER_SIZE));
        state.undo();
        QCOMPARE(state.tileColors(), initial_colors);
        QCOMPARE(state.charset(), initial_charset);
    }
}

void TestStateAndCommands::testPasteCommandCrossWidthMapStrideAndClipping()
{
    // Source 10x10 map: 3x2 block at (1, 1) has cells {11,12,13} and {21,22,23}.
    State::MapBuffer source_map(100U, uint16_t { 0U });
    for (size_t i = 0; i < source_map.size(); ++i) {
        source_map[i] = static_cast<uint16_t>(i);
    }

    ClipboardPayload range { };
    range.offset = 11; // (1, 1) in width 10
    range.blockSize = 3;
    range.skip = 7; // 10 - 3
    range.count = 2;
    range.type = State::CopyRange::MAP;
    range.mapCells = source_map;

    State dest_state;
    State::MapBuffer initial_dest_map(40U * 25U, 0xFEU);
    QVERIFY(dest_state.replaceMap(QSize(40, 25), initial_dest_map));
    dest_state.clearUndoStack();

    // Paste at (5, 4) -> offset 4 * 40 + 5 = 165. Must use destination stride 40 (NOT source 10!).
    dest_state.paste(4 * 40 + 5, range);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(5, 4)), 11);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(6, 4)), 12);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(7, 4)), 13);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(5, 5)), 21);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(6, 5)), 22);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(7, 5)), 23);
    // Verify cell at offset (165 + 10 = 175 -> (15, 4)) was NOT touched!
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(15, 4)), 0xFE);

    dest_state.undo();
    QCOMPARE(dest_state.map(), initial_dest_map);

    // Paste at bottom-right corner (39, 24) -> offset 24 * 40 + 39 = 999: clips cleanly to 1x1 cell {11}.
    dest_state.paste(24 * 40 + 39, range);
    QCOMPARE(dest_state.map().size(), static_cast<size_t>(40U * 25U));
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(39, 24)), 11);
    QCOMPARE(dest_state.getTileIndexFromMap(QPoint(38, 24)), 0xFE);

    dest_state.undo();
    QCOMPARE(dest_state.map(), initial_dest_map);
}

void TestStateAndCommands::testCutCommandCharsTilesAndMapUndoRedo()
{
    State state;
    State::CharsetBuffer seeded_charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seeded_charset.size(); ++i) {
        seeded_charset[i] = static_cast<uint8_t>((i % 251U) + 1U);
    }
    State::TileColorsBuffer seeded_colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < seeded_colors.size(); ++i) {
        seeded_colors[i] = static_cast<uint8_t>((i % 15U) + 1U); // No 0s!
    }
    State::MapBuffer seeded_map(16U * 16U, 0U);
    for (size_t i = 0; i < seeded_map.size(); ++i) {
        seeded_map[i] = static_cast<uint16_t>((i % 200U) + 5U);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.assignImportedBuffers(seeded_charset, seeded_colors, QSize(16, 16), seeded_map));
    state.clearUndoStack();

    // 1. Cut CHARS (chars 2..3)
    State::CopyRange char_cut { };
    char_cut.offset = 2;
    char_cut.blockSize = 2;
    char_cut.skip = 0;
    char_cut.count = 1;
    char_cut.type = State::CopyRange::CHARS;
    char_cut.tileProperties = state.tileProperties();
    state.cut(char_cut);
    for (size_t byte_index = 16U; byte_index < 32U; ++byte_index) {
        QCOMPARE(state.charset()[byte_index], static_cast<uint8_t>(0U));
    }
    state.undo();
    QCOMPARE(state.charset(), seeded_charset);
    QCOMPARE(state.tileColors(), seeded_colors);

    // 2. Cut TILES (2x2 tile index 3 -> chars 12..15)
    State::CopyRange tile_cut { };
    tile_cut.offset = 3;
    tile_cut.blockSize = 1;
    tile_cut.skip = 0;
    tile_cut.count = 1;
    tile_cut.type = State::CopyRange::TILES;
    tile_cut.tileProperties = state.tileProperties();
    state.cut(tile_cut);
    for (size_t byte_index = 12U * 8U; byte_index < 16U * 8U; ++byte_index) {
        QCOMPARE(state.charset()[byte_index], static_cast<uint8_t>(0U));
    }
    const State::CharsetBuffer after_tile_cut_charset = state.charset();
    state.undo();
    QCOMPARE(state.charset(), seeded_charset);
    QCOMPARE(state.tileColors(), seeded_colors);
    state.redo();
    QCOMPARE(state.charset(), after_tile_cut_charset);
    state.undo();

    // 3. Cut MAP (4x3 rectangle starting at (3, 2))
    State::CopyRange map_cut { };
    map_cut.offset = 2 * 16 + 3;
    map_cut.blockSize = 4;
    map_cut.skip = 16 - 4;
    map_cut.count = 3;
    map_cut.type = State::CopyRange::MAP;
    state.cut(map_cut);
    for (int y = 2; y < 5; ++y) {
        for (int x = 3; x < 7; ++x) {
            QCOMPARE(state.getTileIndexFromMap(QPoint(x, y)), 0);
        }
    }
    const State::MapBuffer after_map_cut = state.map();
    state.undo();
    QCOMPARE(state.map(), seeded_map);
    state.redo();
    QCOMPARE(state.map(), after_map_cut);
}

void TestStateAndCommands::testFlipTileHorizontallyHiResVsMulticolor()
{
    constexpr uint8_t kSeed = 0x1BU; // 0b00'01'10'11 -> 1-bit rev: 0xD8 (11011000); 2-bit rev: 0xE4 (11 10 01 00)

    // (A) Hi-Res (_multicolorMode = false, pen = 10)
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer charset_buffer = state.charset();
        charset_buffer[0] = kSeed;
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.setMulticolorModeDirect(false);
        state.setPenColorDirect(State::PEN_FOREGROUND, 10U);
        state.clearUndoStack();

        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xD8U));
        state.undo();
        QCOMPARE(state.charset()[0], kSeed);
    }

    // (B) Multicolor enabled + FOREGROUND_COLOR_GLOBAL with PEN_FOREGROUND = 7 (< 8 -> VIC-II Hi-Res!)
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer charset_buffer = state.charset();
        charset_buffer[0] = kSeed;
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.setMulticolorModeDirect(true);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 7U);
        state.clearUndoStack();

        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xD8U));
        state.undo();
        QCOMPARE(state.charset()[0], kSeed);
    }

    // (C) Multicolor enabled + effective pen = 10 (>= 8 -> VIC-II Multicolor!) on 1x1 and 2x2 tiles
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer charset_buffer = state.charset();
        charset_buffer[0] = kSeed;
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.setMulticolorModeDirect(true);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 10U);
        state.clearUndoStack();

        QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xE4U));
        state.undo();
        QCOMPARE(state.charset()[0], kSeed);

        // 2x2 multicolor tile swaps left/right character columns AND reverses 2-bit pairs.
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        std::fill(charset_buffer.begin(), charset_buffer.end(), uint8_t { 0U });
        charset_buffer[0] = kSeed; // top-left char row 0
        charset_buffer[8] = 0x30U; // top-right char row 0 (0b00'11'00'00 -> 2-bit rev 0b00'00'11'00 = 0x0C)
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.clearUndoStack();

        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x0CU));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0xE4U));
        state.undo();
        QCOMPARE(state.charset()[0], kSeed);
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x30U));
    }
}

void TestStateAndCommands::testFlipTileVerticallySingleAndMultiChar()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 3), 1 }));
    State::CharsetBuffer charset_buffer = State::makeDefaultCharsetBuffer();
    // 2x3 tile 0 spans 6 chars: (x=0,y=0)->0, (x=1,y=0)->1, (x=0,y=1)->2, (x=1,y=1)->3, (x=0,y=2)->4, (x=1,y=2)->5
    for (int char_row = 0; char_row < 3; ++char_row) {
        for (int row = 0; row < 8; ++row) {
            const int scanline = char_row * 8 + row; // 0..23
            charset_buffer[static_cast<size_t>((char_row * 2 + 0) * 8 + row)] = static_cast<uint8_t>(scanline + 1);
            charset_buffer[static_cast<size_t>((char_row * 2 + 1) * 8 + row)] = static_cast<uint8_t>(101 + scanline);
        }
    }
    state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
    state.clearUndoStack();

    state.tileFlipVertically(0);
    for (int char_row = 0; char_row < 3; ++char_row) {
        for (int row = 0; row < 8; ++row) {
            const int scanline = char_row * 8 + row;
            const int expected_source = 23 - scanline;
            QCOMPARE(
                state.charset()[static_cast<size_t>((char_row * 2 + 0) * 8 + row)],
                static_cast<uint8_t>(expected_source + 1));
            QCOMPARE(
                state.charset()[static_cast<size_t>((char_row * 2 + 1) * 8 + row)],
                static_cast<uint8_t>(101 + expected_source));
        }
    }

    state.undo();
    QCOMPARE(state.charset(), charset_buffer);
}

void TestStateAndCommands::testShiftTileLeftAndRightHiResAndMulticolor()
{
    // (A) Hi-Res 2x1 tile: row 0 = [0x80, 0x01]
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1 }));
        state.setMulticolorModeDirect(false);
        State::CharsetBuffer charset_buffer = State::makeDefaultCharsetBuffer();
        charset_buffer[0] = 0x80U;
        charset_buffer[8] = 0x01U;
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.clearUndoStack();

        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x00U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x03U));

        state.undo();
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x80U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x01U));

        state.tileShiftRight(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xC0U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x00U));

        state.undo();
        QCOMPARE(state.charset(), charset_buffer);
    }

    // (B) Multicolor 2x1 tile (pen >= 8): row 0 = [0xC0, 0x1B] (11 00 00 00 | 00 01 10 11)
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1 }));
        state.setMulticolorModeDirect(true);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 12U);
        State::CharsetBuffer charset_buffer = State::makeDefaultCharsetBuffer();
        charset_buffer[0] = 0xC0U;
        charset_buffer[8] = 0x1BU;
        state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
        state.clearUndoStack();

        // ShiftLeft wraps 2-bit pixel pair: [00 00 00 00 | 01 10 11 11] => [0x00, 0x6F]
        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x00U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x6FU));

        state.undo();
        QCOMPARE(state.charset(), charset_buffer);

        // ShiftRight wraps rightmost 2-bit pair (11) into leftmost bits of char 0: [11 11 00 00 | 00 00 01 10] => [0xF0, 0x06]
        state.tileShiftRight(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xF0U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x06U));

        state.undo();
        QCOMPARE(state.charset(), charset_buffer);
    }
}

void TestStateAndCommands::testShiftTileUpAndDownMultiChar()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer charset_buffer = State::makeDefaultCharsetBuffer();
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int char_row = scanline / 8;
        const int row = scanline % 8;
        charset_buffer[static_cast<size_t>((char_row * 2 + 0) * 8 + row)] = static_cast<uint8_t>(0x10 + scanline);
        charset_buffer[static_cast<size_t>((char_row * 2 + 1) * 8 + row)] = static_cast<uint8_t>(0x20 + scanline);
    }
    state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
    state.clearUndoStack();

    state.tileShiftUp(0);
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int char_row = scanline / 8;
        const int row = scanline % 8;
        const int source_scanline = (scanline + 1) % 16;
        QCOMPARE(
            state.charset()[static_cast<size_t>((char_row * 2 + 0) * 8 + row)],
            static_cast<uint8_t>(0x10 + source_scanline));
        QCOMPARE(
            state.charset()[static_cast<size_t>((char_row * 2 + 1) * 8 + row)],
            static_cast<uint8_t>(0x20 + source_scanline));
    }

    state.undo();
    QCOMPARE(state.charset(), charset_buffer);

    state.tileShiftDown(0);
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int char_row = scanline / 8;
        const int row = scanline % 8;
        const int source_scanline = (scanline + 15) % 16;
        QCOMPARE(
            state.charset()[static_cast<size_t>((char_row * 2 + 0) * 8 + row)],
            static_cast<uint8_t>(0x10 + source_scanline));
        QCOMPARE(
            state.charset()[static_cast<size_t>((char_row * 2 + 1) * 8 + row)],
            static_cast<uint8_t>(0x20 + source_scanline));
    }

    state.undo();
    QCOMPARE(state.charset(), charset_buffer);
}

void TestStateAndCommands::testRotateTileSquareHiResUndoRedo()
{
    // Test 2x2 square tile under _multicolorMode = true with effective pen = 5 (< 8 -> VIC-II Hi-Res!).
    State state;
    state.resetCharsetBuffer();
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    state.setMulticolorModeDirect(true);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_FOREGROUND, 5U);
    state.clearUndoStack();

    QVERIFY(state.canRotateTile(0));

    // Paint an asymmetric L-shape at (0, 0), (0, 1), (0, 2), (1, 2) inside 16x16 pixel space.
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(0, QPoint(0, 1), State::PEN_FOREGROUND, false);
    state.tilePaint(0, QPoint(0, 2), State::PEN_FOREGROUND, false);
    state.tilePaint(0, QPoint(1, 2), State::PEN_FOREGROUND, false);
    const State::CharsetBuffer before_rotate = state.charset();

    // 90-degree clockwise maps (x, y) -> (15 - y, x):
    // (0,0)->(15,0), (0,1)->(14,0), (0,2)->(13,0), (1,2)->(13,1).
    // Note: in Hi-Res mode, State::tileGetPen returns raw 1-bit pixel value (1 = set, 0 = background).
    state.tileRotate(0);
    QCOMPARE(state.tileGetPen(0, QPoint(15, 0)), 1);
    QCOMPARE(state.tileGetPen(0, QPoint(14, 0)), 1);
    QCOMPARE(state.tileGetPen(0, QPoint(13, 0)), 1);
    QCOMPARE(state.tileGetPen(0, QPoint(13, 1)), 1);
    QCOMPARE(state.tileGetPen(0, QPoint(0, 0)), 0);

    // Direct buffer-snapshot undo restores pre-rotation glyph immediately.
    state.undo();
    QCOMPARE(state.charset(), before_rotate);

    // 4x clockwise rotations yield the exact original pattern.
    state.redo();
    state.tileRotate(0);
    state.tileRotate(0);
    state.tileRotate(0);
    QCOMPARE(state.charset(), before_rotate);
}

void TestStateAndCommands::testRotateTileDisabledOnNonSquareAndMulticolorNoOp()
{
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seeded.size(); ++i) {
        seeded[i] = static_cast<uint8_t>((i * 37U + 13U) & 0xFFU);
    }

    auto assert_no_op_rotate = [&](State& target_state, int tile_index) {
        const State::CharsetBuffer expected_charset = target_state.charset();
        QSignalSpy spy_tile(&target_state, &State::tileUpdated);
        QSignalSpy spy_contents(&target_state, &State::contentsChanged);

        QVERIFY(!target_state.canRotateTile(tile_index));
        target_state.tileRotate(tile_index);

        QCOMPARE(target_state.charset(), expected_charset);
        QCOMPARE(target_state.getUndoStack()->count(), 0);
        QVERIFY(target_state.getUndoStack()->isClean());
        QVERIFY(!target_state.isModified());
        QCOMPARE(spy_tile.count(), 0);
        QCOMPARE(spy_contents.count(), 0);
    };

    // (1) Non-square Hi-Res tiles: 2x1, 1x2, 2x3
    for (const QSize non_square_size : { QSize(2, 1), QSize(1, 2), QSize(2, 3) }) {
        State state;
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ non_square_size, 1 }));
        state.setMulticolorModeDirect(false);
        state.clearUndoStack();
        assert_no_op_rotate(state, 0);
    }

    // (2) Square 1x1 & 2x2 Multicolor tiles (effective pen 8..15) in GLOBAL and PER_TILE modes
    for (const QSize square_size : { QSize(1, 1), QSize(2, 2) }) {
        State global_state;
        global_state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(global_state.setTilePropertiesDirect({ square_size, 1 }));
        global_state.setMulticolorModeDirect(true);
        global_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        global_state.setPenColorDirect(State::PEN_FOREGROUND, 8U);
        global_state.clearUndoStack();
        assert_no_op_rotate(global_state, 0);

        State per_tile_state;
        per_tile_state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(per_tile_state.setTilePropertiesDirect({ square_size, 1 }));
        per_tile_state.setMulticolorModeDirect(true);
        per_tile_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        per_tile_state.setPenColorDirect(State::PEN_FOREGROUND, 2U); // Global < 8, per-tile >= 8
        per_tile_state.setTileColorDirect(0, 15U);
        per_tile_state.clearUndoStack();
        assert_no_op_rotate(per_tile_state, 0);
    }
}

void TestStateAndCommands::testInvertTileCommand()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    static constexpr std::array<uint8_t, 4> kPattern = { 0x00U, 0xFFU, 0xAAU, 0x55U };
    for (size_t i = 0; i < 32U; ++i) {
        seeded[i] = kPattern[i % kPattern.size()];
    }
    state.setCharsetBytes(seeded.data(), seeded.size());
    state.clearUndoStack();

    QSignalSpy spy_tile(&state, &State::tileUpdated);
    state.tileInvert(0);
    QCOMPARE(spy_tile.count(), 1);
    for (size_t i = 0; i < 32U; ++i) {
        QCOMPARE(state.charset()[i], static_cast<uint8_t>(~seeded[i]));
    }

    state.undo();
    QCOMPARE(state.charset(), seeded);
}

void TestStateAndCommands::testPaintMapCommandMergeAndBoundedPatch()
{
    State state;
    State::MapBuffer zero_map(128U * 128U, 0x00U);
    QVERIFY(state.replaceMap(QSize(128, 128), zero_map));
    state.clearUndoStack();

    // Stroke (10,10) -> (11,10) -> (12,10) -> re-paint (10,10) within the same merged command.
    state.mapPaint(QPoint(10, 10), 0x42, true);
    state.mapPaint(QPoint(11, 10), 0x42, true);
    state.mapPaint(QPoint(12, 10), 0x42, true);
    state.mapPaint(QPoint(10, 10), 0x42, true);
    QCOMPARE(state.getUndoStack()->count(), 1);

    // Out-of-bounds paint is safely ignored without pushing commands or crashing.
    state.mapPaint(QPoint(-1, 0), 0x99, true);
    state.mapPaint(QPoint(128, 128), 0x99, false);
    QCOMPARE(state.getUndoStack()->count(), 1);

    QCOMPARE(state.getTileIndexFromMap(QPoint(10, 10)), 0x42);
    QCOMPARE(state.getTileIndexFromMap(QPoint(11, 10)), 0x42);
    QCOMPARE(state.getTileIndexFromMap(QPoint(12, 10)), 0x42);

    // Undo MUST restore (10,10)..(12,10) back to 0x00 (never overwritten by intermediate stroke!).
    state.undo();
    QCOMPARE(state.map(), zero_map);
}

void TestStateAndCommands::testFloodFill1024x1024StackSafety()
{
    State state;
    constexpr size_t kTotalCells = 1024U * 1024U;
    QVERIFY(state.replaceMap(QSize(1024, 1024), State::MapBuffer(kTotalCells, 0x00U)));
    state.clearUndoStack();

    QElapsedTimer timer;
    timer.start();
    state.mapFill(QPoint(512, 512), 0x07);
    const qint64 elapsed_ms = timer.elapsed();
    // Under Debug + ASan/UBSan allow generous headroom, while guaranteeing iterative completion.
    QVERIFY2(elapsed_ms < 5000, qPrintable(QStringLiteral("Flood fill took %1 ms").arg(elapsed_ms)));

    for (const uint16_t cell : state.map()) {
        if (cell != 0x07U) {
            QFAIL("Expected all 1,048,576 cells to equal 0x07 after flood fill");
        }
    }

    state.undo();
    for (const uint16_t cell : state.map()) {
        if (cell != 0x00U) {
            QFAIL("Expected all 1,048,576 cells to restore to 0x00 after undo");
        }
    }
}

void TestStateAndCommands::testFloodFillPreservesObstacleWallsOnUndo()
{
    // 10x10 map filled with 0x01; 3x3 ring of 0x09 at (4..6, 4..6) enclosing pocket (5, 5) == 0x01.
    State::MapBuffer initial_map(100U, 0x01U);
    for (int y = 4; y <= 6; ++y) {
        for (int x = 4; x <= 6; ++x) {
            initial_map[static_cast<size_t>(y * 10 + x)] = 0x09U;
        }
    }
    initial_map[static_cast<size_t>(5 * 10 + 5)] = 0x01U;

    State state;
    QVERIFY(state.replaceMap(QSize(10, 10), initial_map));
    state.clearUndoStack();

    // Flood-fill exterior (0, 0) with 0x09 (same value as the pre-existing obstacle ring!).
    state.mapFill(QPoint(0, 0), 0x09);

    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(9, 9)), 0x09);
    // Enclosed pocket at (5, 5) must NOT be reached by 4-way flood fill.
    QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 0x01);

    // Undo MUST preserve the pre-existing 0x09 obstacle ring at (4..6, 4..6) (except (5,5) == 0x01)!
    state.undo();
    QCOMPARE(state.map(), initial_map);
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(6, 6)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 0x01);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x01);
}

void TestStateAndCommands::testFloodFillNegativeOobAndSameTileNoOp()
{
    State state;
    const State::MapBuffer initial_map(64U, 0x03U);
    QVERIFY(state.replaceMap(QSize(8, 8), initial_map));
    state.clearUndoStack();

    static constexpr std::array<QPoint, 5> kOutOfBoundsCoords = {
        QPoint(-1, 0),
        QPoint(0, -1),
        QPoint(8, 0),
        QPoint(0, 8),
        QPoint(INT_MIN, INT_MAX),
    };

    for (const QPoint coord : kOutOfBoundsCoords) {
        const State::FloodFillPlan plan = state.collectFloodFillRegion(coord, 0x03U, 0x05U);
        QVERIFY(plan.coords.empty());
        state.mapFill(coord, 0x05);
    }

    // Same-tile replacement (target == replacement == 0x03) is a clean no-op.
    const State::FloodFillPlan same_plan = state.collectFloodFillRegion(QPoint(2, 2), 0x03U, 0x03U);
    QVERIFY(same_plan.coords.empty());
    state.mapFill(QPoint(2, 2), 0x03);

    QCOMPARE(state.getUndoStack()->count(), 0);
    QCOMPARE(state.map(), initial_map);
}

void TestStateAndCommands::testClearMapCommandUndoRedo()
{
    State state;
    State::MapBuffer patterned(20U * 15U, 0U);
    for (int y = 0; y < 15; ++y) {
        for (int x = 0; x < 20; ++x) {
            patterned[static_cast<size_t>(y * 20 + x)] = static_cast<uint16_t>((x + y * 20) & 0xFF);
        }
    }
    QVERIFY(state.replaceMap(QSize(20, 15), patterned));
    state.clearUndoStack();

    state.mapClear(0x20);
    for (const uint16_t cell : state.map()) {
        QCOMPARE(cell, static_cast<uint16_t>(0x20U));
    }

    state.undo();
    QCOMPARE(state.map(), patterned);
}

void TestStateAndCommands::testResizeMapCommandGrowShrinkAndBounds()
{
    const State::MapBuffer initial = {
        1U, 2U, 3U, 4U,
        5U, 6U, 7U, 8U,
        9U, 10U, 11U, 12U
    };

    State state;
    QVERIFY(state.replaceMap(QSize(4, 3), initial));
    state.clearUndoStack();

    // (A) Grow to 6x5: preserves 4x3 top-left subgrid, zero-pads new columns & rows.
    state.setMapSize(QSize(6, 5));
    QCOMPARE(state.mapSize(), QSize(6, 5));
    QCOMPARE(state.map().size(), static_cast<size_t>(30));
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 6; ++x) {
            const int expected = (x < 4 && y < 3) ? static_cast<int>(initial[static_cast<size_t>(y * 4 + x)]) : 0;
            QCOMPARE(state.getTileIndexFromMap(QPoint(x, y)), expected);
        }
    }
    state.undo();
    QCOMPARE(state.mapSize(), QSize(4, 3));
    QCOMPARE(state.map(), initial);

    // (B) Shrink to 2x2: crops to {{1, 2}, {5, 6}}; undo restores full 4x3!
    state.setMapSize(QSize(2, 2));
    QCOMPARE(state.mapSize(), QSize(2, 2));
    const State::MapBuffer expected_cropped = { 1U, 2U, 5U, 6U };
    QCOMPARE(state.map(), expected_cropped);

    state.undo();
    QCOMPARE(state.mapSize(), QSize(4, 3));
    QCOMPARE(state.map(), initial);

    // (C) Invalid dimensions rejected cleanly preserving map.size() == w * h invariant.
    state.clearUndoStack();
    for (const QSize invalid : { QSize(0, 10), QSize(-5, 5), QSize(4097, 1), QSize(1, 5000) }) {
        state.setMapSize(invalid);
        QVERIFY(!state.replaceMap(invalid, { }));
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), initial);
        QCOMPARE(state.getUndoStack()->count(), 0);
    }
}

void TestStateAndCommands::testSetTilePropertiesCommandUndoRedo()
{
    State state;
    state.setTileIndex(200);
    QCOMPARE(state.getTileIndex(), 200);
    state.clearUndoStack();

    QSignalSpy spy_properties(&state, &State::tilePropertiesUpdated);
    state.setTileProperties({ QSize(2, 2), 64 });

    QCOMPARE(spy_properties.count(), 1);
    QCOMPARE(state.tileProperties().size, QSize(2, 2));
    QCOMPARE(state.tileProperties().interleaved, 64);
    QCOMPARE(state.maxTiles(), 64);
    QVERIFY(state.getTileIndex() >= 0 && state.getTileIndex() < 64);
    QCOMPARE(state.getCharIndexFromTileIndex(1), 1);

    state.undo();
    QCOMPARE(state.tileProperties().size, QSize(1, 1));
    QCOMPARE(state.tileProperties().interleaved, 1);
    QCOMPARE(state.maxTiles(), 256);
}

void TestStateAndCommands::testSetExportPropertiesCommandEquality()
{
    alignas(State::ExportProperties) std::array<uint8_t, sizeof(State::ExportProperties)> raw_a { };
    alignas(State::ExportProperties) std::array<uint8_t, sizeof(State::ExportProperties)> raw_b { };
    raw_a.fill(0xAAU);
    raw_b.fill(0x55U);

    auto* properties_a = new (raw_a.data()) State::ExportProperties();
    auto* properties_b = new (raw_b.data()) State::ExportProperties();

    properties_a->addresses[0] = 0x2000U;
    properties_a->addresses[1] = 0x2800U;
    properties_a->addresses[2] = 0xD800U;
    properties_a->addresses[3] = 0x4800U;
    properties_a->format = State::EXPORT_FORMAT_ASM;
    properties_a->features = State::EXPORT_FEATURE_ALL;
    properties_a->mapWidth = State::MapExportWidth::kAuto;

    properties_b->addresses[0] = 0x2000U;
    properties_b->addresses[1] = 0x2800U;
    properties_b->addresses[2] = 0xD800U;
    properties_b->addresses[3] = 0x4800U;
    properties_b->format = State::EXPORT_FORMAT_ASM;
    properties_b->features = State::EXPORT_FEATURE_ALL;
    properties_b->mapWidth = State::MapExportWidth::kAuto;

    QVERIFY(*properties_a == *properties_b);
    QVERIFY(!(*properties_a != *properties_b));

    State state;
    state.setExportPropertiesDirect(*properties_a);
    state.clearUndoStack();

    // Identical ExportProperties is a no-op (zero undo command pushed).
    state.setExportProperties(*properties_b);
    QCOMPARE(state.getUndoStack()->count(), 0);

    // Changing format, addresses[3], or mapWidth pushes SetExportPropertiesCommand and round-trips undo/redo.
    properties_b->format = State::EXPORT_FORMAT_C;
    state.setExportProperties(*properties_b);
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_C);

    state.undo();
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_ASM);
    state.redo();
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_C);

    properties_b->addresses[3] = 0x5000U;
    state.setExportProperties(*properties_b);
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(state.exportProperties().addresses[3], static_cast<uint16_t>(0x5000U));
    state.undo();
    QCOMPARE(state.exportProperties().addresses[3], static_cast<uint16_t>(0x4800U));

    properties_b->addresses[3] = 0x4800U;
    properties_b->mapWidth = State::MapExportWidth::k16Bit;
    state.setExportProperties(*properties_b);
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(state.exportProperties().mapWidth, State::MapExportWidth::k16Bit);
    state.undo();
    QCOMPARE(state.exportProperties().mapWidth, State::MapExportWidth::kAuto);
}

void TestStateAndCommands::testSetColorMulticolorAndForegroundModeCommands()
{
    State state;
    state.setTileIndex(0);
    state.setTileColorDirect(0, 12U); // >= 8
    state.setPenColorDirect(State::PEN_FOREGROUND, 3U); // < 8
    state.clearUndoStack();

    QSignalSpy spy_color(&state, &State::colorPropertiesUpdated);
    QSignalSpy spy_multicolor(&state, &State::multicolorModeToggled);
    QSignalSpy spy_pen(&state, &State::selectedPenChanged);

    state.setSelectedPen(State::PEN_MULTICOLOR2);
    QCOMPARE(state.getSelectedPen(), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(spy_pen.count(), 1);
    QCOMPARE(spy_pen.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_MULTICOLOR2));

    // Masking & 0x0F across pens 0..3: 0x1F -> 0x0F (15 >= 8).
    state.setColorForPen(State::PEN_BACKGROUND, 0x16);
    QCOMPARE(state.getColorForPen(State::PEN_BACKGROUND), 6);
    QVERIFY(spy_color.count() >= 1);

    // Enable multicolor while GLOBAL FG is 3 (< 8): shouldBeDisplayedInMulticolor2(0) remains false.
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QVERIFY(state.isMulticolorMode());
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    // Switch GLOBAL -> PER_TILE where tile 0 color is 12 (>= 8): crosses into multicolor display!
    spy_multicolor.clear();
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), true);

    // Set tile 0 color from 12 -> 0x15 (& 0x0F == 5 < 8): crosses back to Hi-Res display!
    state.setColorForPen(State::PEN_FOREGROUND, 0x15, 0);
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 0), 5);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), false);

    // Undo back through every command cleanly.
    state.undo();
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 0), 12);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));

    state.undo();
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    state.undo();
    QVERIFY(!state.isMulticolorMode());

    state.undo();
    QCOMPARE(state.getColorForPen(State::PEN_BACKGROUND), 1);

    // FOREGROUND_COLOR_PER_CHAR undo/redo & shouldBeDisplayedInMulticolor2(int) parity with GLOBAL.
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    state.setColorForPen(State::PEN_FOREGROUND, 12); // >= 8
    state.setTileColorDirect(0, 3U); // < 8 (PER_TILE would be Hi-Res)
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    spy_multicolor.clear();
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), true);

    state.undo();
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.redo();
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
}

void TestStateAndCommands::testPaletteColodoreOobMaskingAndRuntimeTr()
{
    const int saved_palette = Palette::activePalette();

    QCOMPARE(static_cast<int>(Palette::COLODORE), 5);
    Palette::setActivePalette(Palette::COLODORE);
    QCOMPARE(Palette::activePalette(), static_cast<int>(Palette::COLODORE));
    QCOMPARE(Palette::getColor(1), QColor(0xFE, 0xFE, 0xFE));
    QCOMPARE(Palette::getColor(10), QColor(0xC4, 0x6C, 0x71)); // Light Red (Colodore)

    // Out-of-bounds color indices mask via & 0x0F without crashing.
    QCOMPARE(Palette::getColor(-1), Palette::getColor(15));
    QCOMPARE(Palette::getColor(16), Palette::getColor(0));
    QCOMPARE(Palette::getColor(255), Palette::getColor(15));

    // Out-of-bounds palette indices clamp to [0, 5].
    Palette::setActivePalette(-3);
    QCOMPARE(Palette::activePalette(), static_cast<int>(Palette::PEPTO));
    Palette::setActivePalette(99);
    QCOMPARE(Palette::activePalette(), static_cast<int>(Palette::COLODORE));

    // Runtime QT_TR_NOOP translation verification via installed QTranslator.
    QCOMPARE(Palette::colorName(0), QStringLiteral("Black"));
    QCOMPARE(Palette::colorName(16), QStringLiteral("Black"));

    StubSpanishTranslator translator;
    QVERIFY(QCoreApplication::installTranslator(&translator));
    QCOMPARE(Palette::colorName(0), QStringLiteral("Negro"));
    QCOMPARE(Palette::colorName(16), QStringLiteral("Negro"));

    QVERIFY(QCoreApplication::removeTranslator(&translator));
    QCOMPARE(Palette::colorName(0), QStringLiteral("Black"));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testTileAtlasCacheDirtyTrackingAndFullInvalidation()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state_a;
    state_a.resetCharsetBuffer();
    state_a.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state_a.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White (#FFFFFF in Pepto)

    State state_b;
    state_b.resetCharsetBuffer();
    state_b.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state_b.setPenColorDirect(State::PEN_FOREGROUND, 1U);
    State::CharsetBuffer charset_b = state_b.charset();
    charset_b[0] = 0xFFU; // Tile 0 top row all white in state_b
    state_b.setCharsetBytes(charset_b.data(), charset_b.size());

    TileAtlasCache cache;
    cache.sync(state_a);
    QCOMPARE(cache.atlasImage().format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(cache.lastSyncedTileCount(), 256);

    const QRect tile0_rect = cache.sourceRectForTile(0);
    const QRect tile5_rect = cache.sourceRectForTile(5);
    QCOMPARE(cache.atlasImage().pixelColor(tile0_rect.topLeft()), QColor(0x00, 0x00, 0x00));
    QCOMPARE(cache.atlasImage().pixelColor(tile5_rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (1) Paint tile 5 on state_a and mark ONLY tile 5 dirty -> incremental 1-tile sync.
    state_a.tilePaint(5, QPoint(0, 0), State::PEN_FOREGROUND, false);
    cache.markTileDirty(5);
    cache.sync(state_a);
    QCOMPARE(cache.lastSyncedTileCount(), 1);
    QCOMPARE(cache.atlasImage().pixelColor(tile5_rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(cache.atlasImage().pixelColor(tile0_rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (2) Switch bound State pointer to state_b WITHOUT calling markAllDirty() -> automatic full invalidation!
    cache.sync(state_b);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile0_rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(cache.atlasImage().pixelColor(tile5_rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (3) Switch global Palette::PEPTO -> Palette::COLODORE -> automatic full invalidation (#FFFFFF -> #FEFEFE)!
    Palette::setActivePalette(Palette::COLODORE);
    cache.sync(state_b);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile0_rect.topLeft()), QColor(0xFE, 0xFE, 0xFE));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testCharsetImageCacheRebuildTriggersAndRendererParity()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state_a;
    state_a.resetCharsetBuffer();
    state_a.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state_a.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White (#FFFFFF in Pepto)

    State state_b;
    state_b.resetCharsetBuffer();

    CharsetImageCache cache;

    // First sync rasterizes and matches the PNG-export renderer pixel-for-pixel.
    const QImage& first = cache.sync(state_a);
    QVERIFY(cache.lastSyncRebuilt());
    QCOMPARE(first.size(), QSize(256, 64));
    QCOMPARE(first.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(first,
        DocumentImageRenderer::renderCharset(state_a, false)
            .convertToFormat(QImage::Format_ARGB32_Premultiplied));

    // (1) Nothing changed -> cached image is reused.
    static_cast<void>(cache.sync(state_a));
    QVERIFY(!cache.lastSyncRebuilt());

    // (2) Charset bytes change: the cache relies on explicit invalidate() from widget slots.
    State::CharsetBuffer charset_buffer = state_a.charset();
    charset_buffer[0] = 0xFFU; // Char 0, row 0: all foreground pixels.
    state_a.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
    static_cast<void>(cache.sync(state_a));
    QVERIFY(!cache.lastSyncRebuilt());
    cache.invalidate();
    QCOMPARE(cache.sync(state_a).pixelColor(0, 0), QColor(0xFF, 0xFF, 0xFF));
    QVERIFY(cache.lastSyncRebuilt());

    // (3) Active document switch -> automatic rebuild.
    static_cast<void>(cache.sync(state_b));
    QVERIFY(cache.lastSyncRebuilt());
    static_cast<void>(cache.sync(state_b));
    QVERIFY(!cache.lastSyncRebuilt());

    // (4) Global palette switch -> automatic rebuild.
    Palette::setActivePalette(Palette::COLODORE);
    static_cast<void>(cache.sync(state_b));
    QVERIFY(cache.lastSyncRebuilt());

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testFormatIndexDecHex()
{
    QCOMPARE(vchar64::formatIndexDecHex(0), QStringLiteral("0 ($00)"));
    QCOMPARE(vchar64::formatIndexDecHex(9), QStringLiteral("9 ($09)"));
    QCOMPARE(vchar64::formatIndexDecHex(66), QStringLiteral("66 ($42)"));
    QCOMPARE(vchar64::formatIndexDecHex(255), QStringLiteral("255 ($FF)"));
    QCOMPARE(vchar64::formatIndexDecHex(300), QStringLiteral("300 ($12C)"));
    QCOMPARE(vchar64::formatIndexDecHex(-1), QStringLiteral("-1"));
}

void TestStateAndCommands::testDocumentImageRendererAndExportPngSelectiveFlags()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    state.setPenColorDirect(State::PEN_BACKGROUND, 6U); // Pepto Blue
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // Pepto White (#FFFFFF)

    // Paint top-left pixel (0, 0) of tile 0 with foreground pen 1; leave (1, 0) as background pen 6.
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, 0U)));

    // (A) Verify QImage dimensions and transparent vs opaque background alpha.
    const QImage charset_opaque = DocumentImageRenderer::renderCharset(state, false);
    QCOMPARE(charset_opaque.size(), QSize(256, 64));
    QCOMPARE(qAlpha(charset_opaque.pixel(1, 0)), 255);
    QCOMPARE(QColor::fromRgba(charset_opaque.pixel(1, 0)), Palette::getColor(6));

    const QImage tileset_transparent = DocumentImageRenderer::renderTileset(state, true);
    QCOMPARE(tileset_transparent.size(), QSize(256, 64)); // 16 cols * 16px, 4 rows * 16px

    const QImage map_transparent = DocumentImageRenderer::renderMap(state, true);
    QCOMPARE(map_transparent.size(), QSize(64, 48)); // 4 * 16 x 3 * 16
    QCOMPARE(qAlpha(map_transparent.pixel(0, 0)), 255);
    QCOMPARE(QColor::fromRgba(map_transparent.pixel(0, 0)), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(qAlpha(map_transparent.pixel(1, 0)), 0);

    // (B) Selective PNG export: tileset ONLY
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base_path, /*exportTileset=*/true, /*exportMap=*/false).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("scene-map.png"))));
    }

    // (C) Selective PNG export: map ONLY
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base_path, /*exportTileset=*/false, /*exportMap=*/true).isOk());
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("scene-map.png"))));
    }

    // (D) Selective PNG export: BOTH tileset & map readable back via QImage::load()
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base_path, /*exportTileset=*/true, /*exportMap=*/true).isOk());

        QImage loaded_tileset;
        QImage loaded_map;
        QVERIFY(loaded_tileset.load(temp_dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(loaded_map.load(temp_dir.filePath(QStringLiteral("scene-map.png"))));
        QCOMPARE(loaded_tileset.size(), QSize(256, 64));
        QCOMPARE(loaded_map.size(), QSize(64, 48));
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testClipboardCodecRoundTripAndAdversarialRejection()
{
    QCOMPARE(QString::fromLatin1(ClipboardCodec::kMimeType), QStringLiteral("application/x-vchar64-clip-v2"));

    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer seeded_charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seeded_charset.size(); ++i) {
        seeded_charset[i] = static_cast<uint8_t>((i * 17U) & 0xFFU);
    }
    State::TileColorsBuffer seeded_colors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < seeded_colors.size(); ++i) {
        seeded_colors[i] = static_cast<uint8_t>(i & 0x0FU);
    }
    State::MapBuffer seeded_map(12U * 8U, 0U);
    for (size_t i = 0; i < seeded_map.size(); ++i) {
        seeded_map[i] = static_cast<uint16_t>(i + 1U);
    }
    QVERIFY(state.assignImportedBuffers(seeded_charset, seeded_colors, QSize(12, 8), seeded_map));

    // Round-trip MAP selection with sourceRowWidth
    State::CopyRange map_selection { };
    map_selection.type = State::CopyRange::MAP;
    map_selection.offset = 1 * 12 + 2;
    map_selection.blockSize = 4;
    map_selection.skip = 12 - 4;
    map_selection.count = 3;
    map_selection.tileProperties = { QSize(-1, -1), -1 };

    const ClipboardPayload extracted = ClipboardCodec::fromStateSelection(state, map_selection);
    const QByteArray encoded = ClipboardCodec::serialize(extracted);
    const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(encoded);
    QVERIFY(decoded_result.isOk());
    QCOMPARE(decoded_result.value().type, State::CopyRange::MAP);
    QCOMPARE(decoded_result.value().blockSize, 4);
    QCOMPARE(decoded_result.value().count, 3);
    QCOMPARE(decoded_result.value().sourceRowWidth, 4);
    QCOMPARE(decoded_result.value().mapCells.size(), static_cast<size_t>(12));

    const State::CopyRange round_tripped_range = decoded_result.value().toCopyRange();
    QCOMPARE(round_tripped_range.sourceRowWidth, 4);

    // Reject empty, bad-magic, and truncated payloads safely.
    QVERIFY(!ClipboardCodec::deserialize(QByteArray { }).isOk());
    QVERIFY(!ClipboardCodec::deserialize(QByteArray("VC64NOPE0123456789012345678901234567890123456789012345")).isOk());
    QVERIFY(!ClipboardCodec::deserialize(encoded.left(encoded.size() - 1)).isOk());
}

void TestStateAndCommands::testActiveDocumentRelayIsolationAndLifecycle()
{
    auto doc_a = std::make_unique<State>();
    auto doc_b = std::make_unique<State>();
    doc_a->resetCharsetBuffer();
    doc_b->resetCharsetBuffer();
    doc_a->clearUndoStack();
    doc_b->clearUndoStack();

    ActiveDocumentRelay relay;
    QCOMPARE(relay.activeState(), nullptr);

    std::vector<State*> observed_transitions;
    connect(&relay, &ActiveDocumentRelay::activeStateChanged, &relay, [&observed_transitions](State* active_state) {
        observed_transitions.push_back(active_state);
    });

    QSignalSpy spy_tile_updated(&relay, &ActiveDocumentRelay::tileUpdated);
    QSignalSpy spy_bytes_updated(&relay, &ActiveDocumentRelay::bytesUpdated);
    QSignalSpy spy_color_updated(&relay, &ActiveDocumentRelay::colorPropertiesUpdated);
    QSignalSpy spy_multicolor(&relay, &ActiveDocumentRelay::multicolorModeToggled);
    QSignalSpy spy_contents(&relay, &ActiveDocumentRelay::contentsChanged);
    QSignalSpy spy_tile_index(&relay, &ActiveDocumentRelay::tileIndexUpdated);
    QSignalSpy spy_map_index(&relay, &ActiveDocumentRelay::mapIndexUpdated);
    QSignalSpy spy_can_undo(&relay, &ActiveDocumentRelay::canUndoChanged);
    QSignalSpy spy_undo_index(&relay, &ActiveDocumentRelay::undoIndexChanged);
    QSignalSpy spy_undo_clean(&relay, &ActiveDocumentRelay::undoCleanChanged);
    QSignalSpy spy_undo_text(&relay, &ActiveDocumentRelay::undoTextChanged);
    QSignalSpy spy_redo_text(&relay, &ActiveDocumentRelay::redoTextChanged);

    auto clear_all_spies = [&]() {
        spy_tile_updated.clear();
        spy_bytes_updated.clear();
        spy_color_updated.clear();
        spy_multicolor.clear();
        spy_contents.clear();
        spy_tile_index.clear();
        spy_map_index.clear();
        spy_can_undo.clear();
        spy_undo_index.clear();
        spy_undo_clean.clear();
        spy_undo_text.clear();
        spy_redo_text.clear();
    };

    // 1. Bind doc_a (and verify idempotent re-bind does not re-emit activeStateChanged).
    relay.setActiveState(doc_a.get());
    relay.setActiveState(doc_a.get());
    QCOMPARE(relay.activeState(), doc_a.get());
    QCOMPARE(observed_transitions.size(), static_cast<size_t>(1));
    QCOMPARE(observed_transitions[0], doc_a.get());

    // Mutate active doc_a -> signals forward through relay.
    State::CopyRange char_cut { };
    char_cut.offset = 0;
    char_cut.blockSize = 1;
    char_cut.skip = 0;
    char_cut.count = 1;
    char_cut.type = State::CopyRange::CHARS;
    char_cut.tileProperties = doc_a->tileProperties();

    doc_a->tilePaint(2, QPoint(0, 0), State::PEN_FOREGROUND, false);
    doc_a->cut(char_cut);
    doc_a->setColorForPen(State::PEN_BACKGROUND, 6);
    doc_a->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    doc_a->setTileIndex(7);
    doc_a->mapAdd();
    doc_a->setMapIndex(0);
    QVERIFY(spy_tile_updated.count() >= 1);
    QVERIFY(spy_bytes_updated.count() >= 1);
    QVERIFY(spy_color_updated.count() >= 1);
    QCOMPARE(spy_multicolor.count(), 1);
    QVERIFY(spy_contents.count() >= 1);
    QCOMPARE(spy_tile_index.count(), 1);
    QCOMPARE(spy_tile_index.first().at(0).toInt(), 7);
    QCOMPARE(spy_map_index.count(), 2);
    QCOMPARE(spy_map_index.at(0).at(0).toInt(), 1);
    QCOMPARE(spy_map_index.at(1).at(0).toInt(), 0);
    QVERIFY(spy_can_undo.count() >= 1);
    QCOMPARE(spy_can_undo.last().at(0).toBool(), true);
    QVERIFY(spy_undo_index.count() >= 4);
    QVERIFY(spy_undo_clean.count() >= 1);
    QCOMPARE(spy_undo_clean.last().at(0).toBool(), false);
    QVERIFY(spy_undo_text.count() >= 1);
    QCOMPARE(spy_undo_text.last().at(0).toString(), QStringLiteral("Add Map"));
    doc_a->undo();
    QVERIFY(spy_redo_text.count() >= 1);
    QCOMPARE(spy_redo_text.last().at(0).toString(), QStringLiteral("Add Map"));

    // 2. Mutate inactive doc_b while doc_a is active -> ZERO relay signals may fire!
    clear_all_spies();
    doc_b->tilePaint(4, QPoint(1, 1), State::PEN_FOREGROUND, false);
    doc_b->cut(char_cut);
    doc_b->setColorForPen(State::PEN_FOREGROUND, 14);
    doc_b->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    doc_b->setTileIndex(12);
    doc_b->mapAdd();
    doc_b->setMapIndex(0);
    doc_b->undo();
    QCOMPARE(spy_tile_updated.count(), 0);
    QCOMPARE(spy_bytes_updated.count(), 0);
    QCOMPARE(spy_color_updated.count(), 0);
    QCOMPARE(spy_multicolor.count(), 0);
    QCOMPARE(spy_contents.count(), 0);
    QCOMPARE(spy_tile_index.count(), 0);
    QCOMPARE(spy_map_index.count(), 0);
    QCOMPARE(spy_can_undo.count(), 0);
    QCOMPARE(spy_undo_index.count(), 0);
    QCOMPARE(spy_undo_clean.count(), 0);
    QCOMPARE(spy_undo_text.count(), 0);
    QCOMPARE(spy_redo_text.count(), 0);

    // 3. Switch active state to doc_b -> doc_a becomes completely isolated; doc_b forwards cleanly.
    relay.setActiveState(doc_b.get());
    QCOMPARE(relay.activeState(), doc_b.get());
    QCOMPARE(observed_transitions.size(), static_cast<size_t>(2));
    QCOMPARE(observed_transitions[1], doc_b.get());
    clear_all_spies();

    doc_a->tilePaint(3, QPoint(0, 0), State::PEN_FOREGROUND, false);
    doc_a->setMapIndex(1);
    doc_a->undo();
    QCOMPARE(spy_tile_updated.count(), 0);
    QCOMPARE(spy_contents.count(), 0);
    QCOMPARE(spy_map_index.count(), 0);
    QCOMPARE(spy_undo_index.count(), 0);

    doc_b->tileInvert(4);
    QVERIFY(doc_b->replaceMaps(doc_b->mapSize(), { doc_b->map(), doc_b->map() }));
    doc_b->setMapIndex(1);
    QCOMPARE(spy_tile_updated.count(), 1);
    QCOMPARE(spy_tile_updated.first().at(0).toInt(), 4);
    QCOMPARE(spy_map_index.count(), 1);
    QCOMPARE(spy_map_index.first().at(0).toInt(), 1);
    QVERIFY(spy_contents.count() >= 1);
    QCOMPARE(spy_undo_index.count(), 1);

    // 4. Destroy currently active doc_b directly -> QObject::destroyed handler must detach & emit nullptr!
    State* raw_doc_b = doc_b.get();
    Q_UNUSED(raw_doc_b);
    doc_b.reset();
    QCOMPARE(relay.activeState(), nullptr);
    QCOMPARE(observed_transitions.size(), static_cast<size_t>(3));
    QCOMPARE(observed_transitions[2], nullptr);
}

void TestStateAndCommands::testFileUtilsPathBoundaryAndReplaceExtension()
{
    QVERIFY(FileUtils::getShortNativePath(QString()).isEmpty());
    QVERIFY(FileUtils::replaceExtension(QString(), QStringLiteral("bin")).isEmpty());

#ifdef Q_OS_UNIX
    const QString home_path = QDir::cleanPath(QDir::homePath());
    if (!home_path.isEmpty() && home_path != QStringLiteral("/")) {
        QCOMPARE(FileUtils::getShortNativePath(home_path), QStringLiteral("~"));
        QCOMPARE(
            FileUtils::getShortNativePath(home_path + QStringLiteral("/progs/c64/demo.vchar64proj")),
            QStringLiteral("~/progs/c64/demo.vchar64proj"));

        // Sibling home prefix (e.g. /Users/alice vs /Users/alice_smith) MUST NOT match '~'!
        const QString sibling_prefix_path = home_path + QStringLiteral("_smith/demo.vchar64proj");
        const QString shortened_sibling = FileUtils::getShortNativePath(sibling_prefix_path);
        QVERIFY2(
            !shortened_sibling.startsWith(QLatin1Char('~')),
            qPrintable(QStringLiteral("Unexpected '~' shortening on sibling prefix: %1").arg(shortened_sibling)));
        QCOMPARE(shortened_sibling, QDir::toNativeSeparators(QDir::cleanPath(sibling_prefix_path)));
    }
#endif

    // Multi-dot filenames preserve completeBaseName() and normalize leading dots on newExtension.
    QCOMPARE(
        FileUtils::replaceExtension(QStringLiteral("/tmp/c64/level.1.vchar64proj"), QStringLiteral("bin")),
        QDir(QStringLiteral("/tmp/c64")).filePath(QStringLiteral("level.1.bin")));
    QCOMPARE(
        FileUtils::replaceExtension(QStringLiteral("/tmp/c64/level.1.vchar64proj"), QStringLiteral(".prg")),
        QDir(QStringLiteral("/tmp/c64")).filePath(QStringLiteral("level.1.prg")));

    // Extensionless path in directory appends extension without chopping last character.
    QCOMPARE(
        FileUtils::replaceExtension(QStringLiteral("/tmp/c64/untitled"), QStringLiteral("c")),
        QDir(QStringLiteral("/tmp/c64")).filePath(QStringLiteral("untitled.c")));

    // Bare filenames (no directory separator) do NOT prepend "./" and do NOT chop last character.
    QCOMPARE(
        FileUtils::replaceExtension(QStringLiteral("untitled"), QStringLiteral("s")),
        QStringLiteral("untitled.s"));
    QCOMPARE(
        FileUtils::replaceExtension(QStringLiteral("hero.v2.ctm"), QStringLiteral(".h")),
        QStringLiteral("hero.v2.h"));
}

void TestStateAndCommands::testFileUtilsClassifyDroppedFiles()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto touch = [&temp_dir](const QString& name) {
        const QString file_path = temp_dir.filePath(name);
        QFile file(file_path);
        if (!file.open(QIODevice::WriteOnly)) {
            return QString();
        }
        file.write("x", 1);
        return QFileInfo(file_path).absoluteFilePath();
    };

    const QString koala = touch(QStringLiteral("picture.koa"));
    const QString ctm = touch(QStringLiteral("level.ctm"));
    const QString vsf = touch(QStringLiteral("snapshot.vsf"));
    const QString prg_upper = touch(QStringLiteral("FONT.PRG"));
    const QString kla_upper = touch(QStringLiteral("TITLE.KLA"));
    const QString project = touch(QStringLiteral("hero.v2.vchar64proj"));
    const QString png = touch(QStringLiteral("sprite.png"));
    const QString bmp = touch(QStringLiteral("tile.bmp"));
    const QString jpg = touch(QStringLiteral("photo.jpg"));
    const QString jpeg_upper = touch(QStringLiteral("COVER.JPEG"));
    const QString gif = touch(QStringLiteral("anim.gif"));
    const QString webp = touch(QStringLiteral("icon.webp"));
    const QString ttf = touch(QStringLiteral("demo.ttf"));
    const QString otf_upper = touch(QStringLiteral("UPPER.OTF"));
    const QString text = touch(QStringLiteral("notes.txt"));
    const QString no_suffix = touch(QStringLiteral("README"));
    for (const QString& path :
        { koala, ctm, vsf, prg_upper, kla_upper, project, png, bmp, jpg, jpeg_upper, gif, webp, ttf, otf_upper, text,
            no_suffix }) {
        QVERIFY(!path.isEmpty());
    }
    QVERIFY(QDir(temp_dir.path()).mkdir(QStringLiteral("folder.bin")));

    const QList<QUrl> urls = {
        QUrl::fromLocalFile(koala), // import, dropped first
        QUrl::fromLocalFile(png), // image import, interleaved
        QUrl::fromLocalFile(ctm),
        QUrl(QStringLiteral("https://example.com/remote.prg")), // not local
        QUrl::fromLocalFile(vsf),
        QUrl::fromLocalFile(bmp),
        QUrl::fromLocalFile(text), // unsupported: would load as raw bytes
        QUrl::fromLocalFile(prg_upper), // uppercase suffix
        QUrl::fromLocalFile(jpg),
        QUrl::fromLocalFile(temp_dir.filePath(QStringLiteral("missing.bin"))), // does not exist
        QUrl::fromLocalFile(temp_dir.filePath(QStringLiteral("folder.bin"))), // directory
        QUrl::fromLocalFile(kla_upper), // uppercase Koala suffix
        QUrl::fromLocalFile(jpeg_upper), // uppercase JPEG suffix
        QUrl::fromLocalFile(png), // duplicate image
        QUrl::fromLocalFile(no_suffix), // no suffix
        QUrl::fromLocalFile(ctm), // duplicate
        QUrl::fromLocalFile(gif),
        QUrl::fromLocalFile(project), // multi-dot stem
        QUrl::fromLocalFile(webp),
        QUrl::fromLocalFile(ttf), // TrueType font import
        QUrl::fromLocalFile(otf_upper), // uppercase OpenType font suffix
        QUrl::fromLocalFile(ttf), // duplicate font
    };

    // Render as "action|path" strings so a failure prints a readable diff.
    const auto describe = [](const QList<FileUtils::DroppedFile>& files) {
        QStringList descriptions;
        for (const FileUtils::DroppedFile& dropped_file : files) {
            const char* action = "";
            switch (dropped_file.action) {
            case FileUtils::DropAction::Open:
                action = "open";
                break;
            case FileUtils::DropAction::ImportKoala:
                action = "koala";
                break;
            case FileUtils::DropAction::ImportViceSnapshot:
                action = "vice";
                break;
            case FileUtils::DropAction::ImportImage:
                action = "image";
                break;
            case FileUtils::DropAction::ImportFont:
                action = "font";
                break;
            }
            descriptions.append(QStringLiteral("%1|%2").arg(QLatin1String(action), dropped_file.path));
        }
        return descriptions;
    };

    // Opens first (drop order), then imports (drop order).
    const QStringList expected = {
        QStringLiteral("open|") + ctm,
        QStringLiteral("open|") + prg_upper,
        QStringLiteral("open|") + project,
        QStringLiteral("koala|") + koala,
        QStringLiteral("image|") + png,
        QStringLiteral("vice|") + vsf,
        QStringLiteral("image|") + bmp,
        QStringLiteral("image|") + jpg,
        QStringLiteral("koala|") + kla_upper,
        QStringLiteral("image|") + jpeg_upper,
        QStringLiteral("image|") + gif,
        QStringLiteral("image|") + webp,
        QStringLiteral("font|") + ttf,
        QStringLiteral("font|") + otf_upper,
    };
    QCOMPARE(describe(FileUtils::classifyDroppedFiles(urls)), expected);

    QVERIFY(FileUtils::classifyDroppedFiles({ }).isEmpty());
    QVERIFY(FileUtils::classifyDroppedFiles({ QUrl::fromLocalFile(text) }).isEmpty());
}

void TestStateAndCommands::testEcmPenBackground3AndStateLifecycle()
{
    State state;
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QVERIFY(!state.isExtendedColorMode());
    QVERIFY(!state.isMulticolorMode());
    QCOMPARE(static_cast<int>(State::PEN_MAX), 5);
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));

    static constexpr std::array<int, State::PEN_MAX> kExpectedDefaults = { 1, 5, 7, 11, 6 };
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        QCOMPARE(Palette::getColorForPen(nullptr, pen), Palette::getColor(kExpectedDefaults[static_cast<size_t>(pen)]));
    }

    QSignalSpy spy_color(&state, &State::colorPropertiesUpdated);
    state.setColorForPen(State::PEN_BACKGROUND3, 0x1A);
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 10);
    QCOMPARE(spy_color.count(), 1);
    QCOMPARE(spy_color.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_BACKGROUND3));
    QVERIFY(state.isModified());

    state.undo();
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
    state.redo();
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 10);

    const int undo_count_before_no_op = state.getUndoStack()->count();
    spy_color.clear();
    state.setColorForPen(State::PEN_BACKGROUND3, 10);
    QCOMPARE(spy_color.count(), 0);
    QCOMPARE(state.getUndoStack()->count(), undo_count_before_no_op);

    state.setColorForPen(State::PEN_BACKGROUND, 1);
    state.setColorForPen(State::PEN_MULTICOLOR1, 2);
    state.setColorForPen(State::PEN_MULTICOLOR2, 3);
    state.setColorForPen(State::PEN_BACKGROUND3, 4);

    QCOMPARE(State::penForExtendedBgBank(0), static_cast<int>(State::PEN_BACKGROUND));
    QCOMPARE(State::penForExtendedBgBank(1), static_cast<int>(State::PEN_MULTICOLOR1));
    QCOMPARE(State::penForExtendedBgBank(2), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(State::penForExtendedBgBank(3), static_cast<int>(State::PEN_BACKGROUND3));

    // Outside ECM, every char uses PEN_BACKGROUND ($D021).
    QCOMPARE(state.getBackgroundColorForChar(0), 1);
    QCOMPARE(state.getBackgroundColorForChar(65), 1);
    QCOMPARE(state.getBackgroundColorForChar(129), 1);
    QCOMPARE(state.getBackgroundColorForChar(193), 1);

    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE));
    QCOMPARE(state.getBackgroundColorForChar(0), 1);
    QCOMPARE(state.getBackgroundColorForChar(65), 2);
    QCOMPARE(state.getBackgroundColorForChar(129), 3);
    QCOMPARE(state.getBackgroundColorForChar(193), 4);

    state.setColorForPen(State::PEN_BACKGROUND3, 12);
    State copied;
    copied.copyState(state);
    QCOMPARE(copied.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(copied.isExtendedColorMode());
    QCOMPARE(copied.getGlobalColorForPen(State::PEN_BACKGROUND3), 12);

    copied.reset();
    QCOMPARE(copied.characterMode(), State::CHARACTER_MODE_HIRES);
    QVERIFY(!copied.isExtendedColorMode());
    QCOMPARE(copied.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
}

void TestStateAndCommands::testSetCharacterModeAndMulticolorUndoFromEcm()
{
    State state;
    QSignalSpy spy_char_mode(&state, &State::characterModeChanged);
    QSignalSpy spy_multicolor(&state, &State::multicolorModeToggled);

    // HIRES -> EXTENDED_COLOR: emits characterModeChanged once, 0 multicolorModeToggled.
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.isExtendedColorMode());
    QVERIFY(!state.isMulticolorMode());
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_char_mode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_multicolor.count(), 0);

    // Setting already-active mode must be a complete no-op.
    const int count_after_enter_ecm = state.getUndoStack()->count();
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_char_mode.count(), 0);
    QCOMPARE(spy_multicolor.count(), 0);
    QCOMPARE(state.getUndoStack()->count(), count_after_enter_ecm);

    // EXTENDED_COLOR -> HIRES: emits characterModeChanged once, 0 multicolorModeToggled.
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_char_mode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(spy_multicolor.count(), 0);

    // HIRES -> EXTENDED_COLOR -> MULTICOLOR: crossing into MC emits multicolorModeToggled(true).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    spy_char_mode.clear();
    spy_multicolor.clear();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_char_mode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), true);

    // MULTICOLOR -> EXTENDED_COLOR: leaving MC emits multicolorModeToggled(false).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_char_mode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), false);

    // SetCharacterModeCommand undo from ECM must revert to EXTENDED_COLOR (not Hi-Res).
    state.clearUndoStack();
    spy_char_mode.clear();
    spy_multicolor.clear();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), true);
    spy_char_mode.clear();

    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(spy_char_mode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_multicolor.count(), 1);
    QCOMPARE(spy_multicolor.takeFirst().at(0).toBool(), false);

    state.redo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);

    // Non-destructive mode switching & Multicolor display gating.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    State::CharsetBuffer sentinel = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < sentinel.size(); ++i) {
        sentinel[i] = static_cast<uint8_t>((i * 37U + 11U) & 0xFFU);
    }
    state.setCharsetBytes(sentinel.data(), sentinel.size());
    state.setPenColorDirect(State::PEN_FOREGROUND, 15U);
    state.setTileColorDirect(0, 15U);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    for (size_t i = static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE); i < sentinel.size(); ++i) {
        QCOMPARE(state.charset()[i], sentinel[i]);
    }
}

void TestStateAndCommands::testEcmGlyphAliasingAndWriteTilePixelPenBgClearing()
{
    struct ExposedState final : public State {
        using State::getCharFromTile;
        using State::setCharForTile;
    };

    ExposedState state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);

    // 6-bit aliasing contract.
    QCOMPARE(state.effectiveCharIndex(-1), 0);
    QCOMPARE(state.effectiveCharIndex(0), 0);
    QCOMPARE(state.effectiveCharIndex(63), 63);
    QCOMPARE(state.effectiveCharIndex(64), 0);
    QCOMPARE(state.effectiveCharIndex(65), 1);
    QCOMPARE(state.effectiveCharIndex(129), 1);
    QCOMPARE(state.effectiveCharIndex(193), 1);
    QCOMPARE(state.effectiveCharIndex(255), 63);
    QCOMPARE(state.effectiveCharIndex(256), 63);

    // Out-of-range char_index >= 256 must be rejected BEFORE effectiveCharIndex() wraps it.
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    std::fill_n(seeded.data(), 16U, uint8_t { 0xFFU }); // glyphs 0 and 1 all-ones
    state.setCharsetBytes(seeded.data(), seeded.size());
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), State::kMaxInterleaved }));
    // Tile 1 sub-char (0, 0) -> 1 (valid), sub-char (1, 0) -> 1 + 255 = 256 (OOB: must NOT wrap to 0!).
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), 1);
    QCOMPARE(state.tileGetPen(1, QPoint(8, 0)), 0);
    const State::CharGlyph out_of_bounds_glyph = state.getCharFromTile(1, 1, 0);
    QCOMPARE(out_of_bounds_glyph, (State::CharGlyph { }));
    static constexpr State::CharGlyph kZeroedGlyph { };
    state.setCharForTile(1, 1, 0, kZeroedGlyph);
    QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xFFU));

    // Reset to 1x1 blank ECM state for aliasing and pen-clearing tests.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));
    state.resetCharsetBuffer();
    state.clearUndoStack();

    // Painting pixel (0, 0) of tile 65 (bank 1, glyph 1) sets bit 7 of glyph 1 and aliases banks 0..3.
    state.tilePaint(65, QPoint(0, 0), State::PEN_FOREGROUND, false);
    QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x80U));
    QCOMPARE(state.charset()[65 * 8], static_cast<uint8_t>(0x00U));
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), 1);
    QCOMPARE(state.tileGetPen(65, QPoint(0, 0)), 1);
    QCOMPARE(state.tileGetPen(129, QPoint(0, 0)), 1);
    QCOMPARE(state.tileGetPen(193, QPoint(0, 0)), 1);

    // Verify isBackgroundPen() across ECM, Hi-Res, and Multicolor.
    QVERIFY(state.isBackgroundPen(State::PEN_BACKGROUND));
    QVERIFY(state.isBackgroundPen(State::PEN_MULTICOLOR1));
    QVERIFY(state.isBackgroundPen(State::PEN_MULTICOLOR2));
    QVERIFY(state.isBackgroundPen(State::PEN_BACKGROUND3));
    QVERIFY(!state.isBackgroundPen(State::PEN_FOREGROUND));

    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    QVERIFY(state.isBackgroundPen(State::PEN_BACKGROUND));
    QVERIFY(state.isBackgroundPen(State::PEN_MULTICOLOR1));
    QVERIFY(state.isBackgroundPen(State::PEN_MULTICOLOR2));
    QVERIFY(state.isBackgroundPen(State::PEN_BACKGROUND3));
    QVERIFY(!state.isBackgroundPen(State::PEN_FOREGROUND));

    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    QVERIFY(state.isBackgroundPen(State::PEN_BACKGROUND));
    QVERIFY(!state.isBackgroundPen(State::PEN_MULTICOLOR1));
    QVERIFY(!state.isBackgroundPen(State::PEN_MULTICOLOR2));
    QVERIFY(!state.isBackgroundPen(State::PEN_BACKGROUND3));
    QVERIFY(!state.isBackgroundPen(State::PEN_FOREGROUND));

    // Seed pixels (0,0), (1,0), (2,0), (3,0) of glyph 1 to FG and clear each with BG0..BG3.
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.resetCharsetBuffer();
    state.clearUndoStack();
    state.tilePaint(1, QPoint(0, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(1, QPoint(1, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(1, QPoint(2, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(1, QPoint(3, 0), State::PEN_FOREGROUND, false);
    QCOMPARE(state.charset()[8], static_cast<uint8_t>(0xF0U));

    state.tilePaint(65, QPoint(0, 0), State::PEN_BACKGROUND, false);
    state.tilePaint(65, QPoint(1, 0), State::PEN_MULTICOLOR1, false);
    state.tilePaint(65, QPoint(2, 0), State::PEN_MULTICOLOR2, false);
    state.tilePaint(65, QPoint(3, 0), State::PEN_BACKGROUND3, false);
    QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x00U));

    for (int i = 0; i < 4; ++i) {
        state.undo();
    }
    QCOMPARE(state.charset()[8], static_cast<uint8_t>(0xF0U));
}

void TestStateAndCommands::testEcmBankWrap63To64AcrossCopyPasteClearRotateAndShift()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);

    // 1. Contiguous 3x3 tile 7 straddles chars 63..71 -> physical glyphs {63, 0, 1, 2, 3, 4, 5, 6, 7}.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(3, 3), 1 }));
    State::CharsetBuffer seed = State::makeDefaultCharsetBuffer();
    for (size_t glyph_index = 0U; glyph_index < 8U; ++glyph_index) {
        for (size_t row = 0U; row < 8U; ++row) {
            seed[glyph_index * 8U + row] = static_cast<uint8_t>(0x10U + glyph_index * 8U + row);
        }
    }
    for (size_t row = 0; row < 8; ++row) {
        seed[63U * 8U + row] = static_cast<uint8_t>(0xA0U + row);
    }
    for (int char_index = 64; char_index <= 71; ++char_index) {
        for (size_t row = 0; row < 8; ++row) {
            seed[static_cast<size_t>(char_index) * 8U + row] = static_cast<uint8_t>(0x5AU ^ static_cast<uint8_t>(char_index));
        }
    }
    state.setCharsetBytes(seed.data(), seed.size());
    state.clearUndoStack();

    state.tileClear(7);
    for (int glyph_index = 0; glyph_index < 8; ++glyph_index) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(glyph_index) * 8U + row], uint8_t { 0U });
        }
    }
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[63U * 8U + row], uint8_t { 0U });
    }
    // Raw bytes at chars 64..71 must remain untouched.
    for (int char_index = 64; char_index <= 71; ++char_index) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(char_index) * 8U + row], seed[static_cast<size_t>(char_index) * 8U + row]);
        }
    }

    state.undo();
    QCOMPARE(state.charset(), seed);

    // 2. Non-self-aliased interleaved 2x2 tile straddling bank boundary:
    //    tile 62 with interleaved = 2 -> logical {62, 64, 66, 68} -> physical {62, 0, 2, 4}.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 2 }));
    QVERIFY(!state.hasAliasedSubChars(62));
    QVERIFY(state.canRotateTile(62));
    static constexpr std::array<int, 4> kTile62PhysicalChars = { 62, 0, 2, 4 };
    for (size_t i = 0; i < kTile62PhysicalChars.size(); ++i) {
        const size_t base = static_cast<size_t>(kTile62PhysicalChars[i]) * 8U;
        for (size_t row = 0; row < 8; ++row) {
            seed[base + row] = static_cast<uint8_t>((i + 1U) * 17U + row);
        }
    }
    state.setCharsetBytes(seed.data(), seed.size());
    state.clearUndoStack();

    // Rotate 90 deg clockwise + undo.
    state.tileRotate(62);
    QVERIFY(state.charset() != seed);
    for (int char_index = 64; char_index <= 71; ++char_index) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(char_index) * 8U + row], seed[static_cast<size_t>(char_index) * 8U + row]);
        }
    }
    state.undo();
    QCOMPARE(state.charset(), seed);

    // Flip H/V and Shift L/R/U/D across bank wrap + undo.
    state.tileFlipHorizontally(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    state.tileFlipVertically(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    state.tileShiftLeft(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    state.tileShiftRight(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    state.tileShiftUp(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    state.tileShiftDown(62);
    QVERIFY(state.charset() != seed);
    state.undo();
    QCOMPARE(state.charset(), seed);

    // Raw 64..71 untouched after all spatial ops.
    for (int char_index = 64; char_index <= 71; ++char_index) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(char_index) * 8U + row], seed[static_cast<size_t>(char_index) * 8U + row]);
        }
    }

    // 3. _pasteChars across 63 -> 64 and logical Color RAM preservation.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::CharsetBuffer paste_chars_source = State::makeDefaultCharsetBuffer();
    State::TileColorsBuffer paste_colors_source(static_cast<size_t>(State::kMaxArbitraryTiles), uint8_t { 1U });
    for (size_t char_index = 0U; char_index < 4U; ++char_index) {
        std::fill_n(paste_chars_source.data() + char_index * 8U, 8U, static_cast<uint8_t>(0x30U + char_index));
        paste_colors_source[char_index] = static_cast<uint8_t>(10U + char_index);
    }

    state.setTileColorDirect(0, 5U);
    state.setTileColorDirect(1, 6U);
    state.setTileColorDirect(62, 1U);
    state.setTileColorDirect(63, 2U);
    state.setTileColorDirect(64, 3U);
    state.setTileColorDirect(65, 4U);
    state.clearUndoStack();

    ClipboardPayload char_payload { };
    char_payload.offset = 0;
    char_payload.blockSize = 4;
    char_payload.skip = 0;
    char_payload.count = 1;
    char_payload.sourceRowWidth = 16;
    char_payload.type = State::CopyRange::CHARS;
    char_payload.tileProperties = state.tileProperties();
    char_payload.charset = paste_chars_source;
    char_payload.tileColors = paste_colors_source;

    QSignalSpy spy_bytes(&state, &State::bytesUpdated);
    state.paste(62, char_payload);

    // Physical glyphs 62, 63, 0, 1 receive copied bytes.
    QCOMPARE(state.charset()[62 * 8], uint8_t { 0x30U });
    QCOMPARE(state.charset()[63 * 8], uint8_t { 0x31U });
    QCOMPARE(state.charset()[0 * 8], uint8_t { 0x32U });
    QCOMPARE(state.charset()[1 * 8], uint8_t { 0x33U });
    // Raw 64..65 remain untouched.
    QCOMPARE(state.charset()[64 * 8], seed[64 * 8]);
    QCOMPARE(state.charset()[65 * 8], seed[65 * 8]);
    // All bytesUpdated positions must be < 512.
    QCOMPARE(spy_bytes.count(), 4);
    static constexpr std::array<int, 4> kExpectedBytePositions = { 62 * 8, 63 * 8, 0 * 8, 1 * 8 };
    for (int i = 0; i < 4; ++i) {
        QCOMPARE(spy_bytes.at(i).at(0).toInt(), kExpectedBytePositions[static_cast<size_t>(i)]);
        QCOMPARE(spy_bytes.at(i).at(1).toInt(), 8);
    }
    // Logical Color RAM updates 62..65 without touching 0..1.
    QCOMPARE(state.tileColors()[62], uint8_t { 10U });
    QCOMPARE(state.tileColors()[63], uint8_t { 11U });
    QCOMPARE(state.tileColors()[64], uint8_t { 12U });
    QCOMPARE(state.tileColors()[65], uint8_t { 13U });
    QCOMPARE(state.tileColors()[0], uint8_t { 5U });
    QCOMPARE(state.tileColors()[1], uint8_t { 6U });

    state.undo();
    QCOMPARE(state.charset(), seed);
    QCOMPARE(state.tileColors()[62], uint8_t { 1U });
    QCOMPARE(state.tileColors()[63], uint8_t { 2U });
    QCOMPARE(state.tileColors()[64], uint8_t { 3U });
    QCOMPARE(state.tileColors()[65], uint8_t { 4U });

    // 4. _pasteTiles for 3x3 tile 7 straddling 63..71 -> physical {63, 0..7}.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(3, 3), 1 }));
    State::CharsetBuffer tile_paste_source = State::makeDefaultCharsetBuffer();
    for (size_t glyph_index = 0U; glyph_index < 9U; ++glyph_index) {
        std::fill_n(tile_paste_source.data() + glyph_index * 8U, 8U, static_cast<uint8_t>(0xC0U + glyph_index));
    }
    State::TileColorsBuffer tile_paste_colors = State::makeDefaultTileColorsBuffer();
    tile_paste_colors[0] = 9U;
    state.setTileColorDirect(7, 2U);
    ClipboardPayload tile_payload { };
    tile_payload.offset = 0;
    tile_payload.blockSize = 1;
    tile_payload.skip = 0;
    tile_payload.count = 1;
    tile_payload.sourceRowWidth = 1;
    tile_payload.type = State::CopyRange::TILES;
    tile_payload.tileProperties = state.tileProperties();
    tile_payload.charset = tile_paste_source;
    tile_payload.tileColors = tile_paste_colors;

    spy_bytes.clear();
    state.paste(7, tile_payload);
    QCOMPARE(state.charset()[63 * 8], uint8_t { 0xC0U });
    for (size_t glyph_index = 0U; glyph_index < 8U; ++glyph_index) {
        QCOMPARE(state.charset()[glyph_index * 8U], static_cast<uint8_t>(0xC1U + glyph_index));
    }
    for (int char_index = 64; char_index <= 71; ++char_index) {
        QCOMPARE(state.charset()[static_cast<size_t>(char_index) * 8U], seed[static_cast<size_t>(char_index) * 8U]);
    }
    for (const QList<QVariant>& emission : spy_bytes) {
        QVERIFY(emission.at(0).toInt() < State::ECM_CHAR_BUFFER_SIZE);
    }
    QCOMPARE(state.tileColors()[7], uint8_t { 9U });

    state.undo();
    QCOMPARE(state.charset(), seed);
    QCOMPARE(state.tileColors()[7], uint8_t { 2U });
}

void TestStateAndCommands::testEcmSelfAliasedTileGuardAndInvertDeduplication()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);

    // Contiguous 8x8 tiles (interleaved == 1) never self-alias.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(8, 8), 1 }));
    for (int tile_index = 0; tile_index < state.maxTiles(); ++tile_index) {
        QVERIFY(!state.hasAliasedSubChars(tile_index));
    }

    // 2x2 with interleaved = 32 -> {0, 32, 64, 96} -> {0, 32, 0, 32} (self-aliased).
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 32 }));
    QVERIFY(state.hasAliasedSubChars(0));
    QVERIFY(!state.canRotateTile(0));

    // 2x2 with interleaved = 64 -> {0, 64, 128, 192} -> {0, 0, 0, 0} (4x self-aliased).
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 64 }));
    QVERIFY(state.hasAliasedSubChars(0));
    QVERIFY(!state.canRotateTile(0));

    static constexpr State::CharGlyph kInitialGlyph { 0xAAU, 0x55U, 0x0FU, 0xF0U, 0x01U, 0x80U, 0x00U, 0xFFU };
    State::CharsetBuffer charset_buffer = State::makeDefaultCharsetBuffer();
    std::copy_n(kInitialGlyph.data(), 8U, charset_buffer.data());
    state.setCharsetBytes(charset_buffer.data(), charset_buffer.size());
    state.clearUndoStack();

    const int initial_undo_count = state.getUndoStack()->count();
    state.tileRotate(0);
    state.tileFlipHorizontally(0);
    state.tileFlipVertically(0);
    state.tileShiftLeft(0);
    state.tileShiftRight(0);
    state.tileShiftUp(0);
    state.tileShiftDown(0);
    QCOMPARE(state.getUndoStack()->count(), initial_undo_count);
    QCOMPARE(state.charset(), charset_buffer);

    // _tileInvert must invert physical glyph 0 exactly ONCE (not 4 times!).
    state.tileInvert(0);
    static constexpr State::CharGlyph kExpectedInvertedGlyph { 0x55U, 0xAAU, 0xF0U, 0x0FU, 0xFEU, 0x7FU, 0xFFU, 0x00U };
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], kExpectedInvertedGlyph[row]);
    }

    state.undo();
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], kInitialGlyph[row]);
    }

    state.redo();
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], kExpectedInvertedGlyph[row]);
    }
}

void TestStateAndCommands::testTileAtlasCacheEcmCrossBankDirtyAndContextInvalidation()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U); // Red
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U); // Green
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U); // Blue
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White (#FFFFFF in Pepto)

    TileAtlasCache cache;
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 256);

    // Paint pixel (0, 0) of tile 1 ($01) and mark ONLY tile 1 dirty -> expands to {1, 65, 129, 193}.
    state.tilePaint(1, QPoint(0, 0), State::PEN_FOREGROUND, false);
    cache.markTileDirty(1);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 4);

    static constexpr std::array<std::pair<int, int>, 4> kBankTiles = { {
        { 1, 0 },
        { 65, 2 },
        { 129, 5 },
        { 193, 6 },
    } };
    for (const auto& [tile_index, expected_background_pen] : kBankTiles) {
        const QRect rect = cache.sourceRectForTile(tile_index);
        QCOMPARE(cache.atlasImage().pixelColor(rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
        QCOMPARE(
            cache.atlasImage().pixelColor(rect.topLeft() + QPoint(1, 0)),
            Palette::getColor(expected_background_pen));
    }

    const QRect tile2_rect = cache.sourceRectForTile(2);
    QCOMPARE(cache.atlasImage().pixelColor(tile2_rect.topLeft()), Palette::getColor(0));

    // Mutate $D024 without markAllDirty() -> automatic full context invalidation.
    state.setPenColorDirect(State::PEN_BACKGROUND3, 7U); // Yellow
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(
        cache.atlasImage().pixelColor(cache.sourceRectForTile(193).topLeft() + QPoint(1, 0)),
        Palette::getColor(7));

    // Mode switch without markAllDirty() -> automatic full context invalidation.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 256);

    // Multi-char cross-bank tile (3x3 tile 7 spanning chars 63..71 -> physical 63, 0..7):
    // dirtying tile 0 (glyphs 0..8) must expand to mark tile 7 dirty as well.
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.setTilePropertiesDirect({ QSize(3, 3), 1 }));
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), state.maxTiles());

    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    cache.markTileDirty(0);
    cache.sync(state);
    QVERIFY(cache.lastSyncedTileCount() > 1);
    const QRect tile7_rect = cache.sourceRectForTile(7);
    // Sub-char 1 of tile 7 is char 64 (bank 1, physical glyph 0), located at pixel offset (+8, 0).
    QCOMPARE(cache.atlasImage().pixelColor(tile7_rect.topLeft() + QPoint(8, 0)), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(
        cache.atlasImage().pixelColor(tile7_rect.topLeft() + QPoint(9, 0)),
        Palette::getColor(2));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testDocumentImageRendererAndCharsetCacheEcm()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setPenColorDirect(State::PEN_BACKGROUND, 6U); // Blue
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U); // Red
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U); // Green
    state.setPenColorDirect(State::PEN_BACKGROUND3, 7U); // Yellow

    // Set foreground colors including >= 8 to verify bit 3 never forces 2bpp Multicolor in ECM.
    state.setTileColorDirect(1, 1U); // White
    state.setTileColorDirect(65, 14U); // Light Blue
    state.setTileColorDirect(129, 10U); // Light Red
    state.setTileColorDirect(193, 13U); // Light Green

    // Paint glyph 1 pixel (0, 0) = 1; (1, 0) = 0.
    state.tilePaint(1, QPoint(0, 0), State::PEN_FOREGROUND, false);
    QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 1U, 65U, 129U, 193U }));

    const QImage charset_opaque = DocumentImageRenderer::renderCharset(state, false);
    QCOMPARE(charset_opaque.format(), QImage::Format_ARGB32);

    CharsetImageCache charset_cache;
    const QImage& cached_charset = charset_cache.sync(state);
    QVERIFY(charset_cache.lastSyncRebuilt());
    QCOMPARE(cached_charset.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(cached_charset, charset_opaque.convertToFormat(QImage::Format_ARGB32_Premultiplied));

    struct BankCellSpec {
        int col;
        int row;
        int map_cell_index;
        int foreground_color;
        int background_color;
        bool background0_transparent;
    };
    static constexpr std::array<BankCellSpec, 4> kBankCells = { {
        { 1, 0, 0, 1, 6, true },
        { 1, 2, 1, 14, 2, false },
        { 1, 4, 2, 10, 5, false },
        { 1, 6, 3, 13, 7, false },
    } };

    for (const BankCellSpec& cell : kBankCells) {
        const int char_x = cell.col * 8;
        const int char_y = cell.row * 8;
        QCOMPARE(QColor::fromRgba(charset_opaque.pixel(char_x, char_y)), Palette::getColor(cell.foreground_color));
        QCOMPARE(QColor::fromRgba(charset_opaque.pixel(char_x + 1, char_y)), Palette::getColor(cell.background_color));
    }

    // Verify BG0-only transparency across renderCharset, renderTileset, and renderMap.
    const QImage charset_transparent = DocumentImageRenderer::renderCharset(state, true);
    const QImage tileset_transparent = DocumentImageRenderer::renderTileset(state, true);
    const QImage map_transparent = DocumentImageRenderer::renderMap(state, true);
    QCOMPARE(charset_transparent.format(), QImage::Format_ARGB32);
    QCOMPARE(tileset_transparent.format(), QImage::Format_ARGB32);
    QCOMPARE(map_transparent.format(), QImage::Format_ARGB32);

    for (const BankCellSpec& cell : kBankCells) {
        const int char_x = cell.col * 8;
        const int char_y = cell.row * 8;
        const int map_x = cell.map_cell_index * 8;

        for (const QImage* image : { &charset_transparent, &tileset_transparent }) {
            const QRgb foreground_pixel = image->pixel(char_x, char_y);
            const QRgb background_pixel = image->pixel(char_x + 1, char_y);
            QCOMPARE(qAlpha(foreground_pixel), 255);
            QCOMPARE(QColor::fromRgba(foreground_pixel), Palette::getColor(cell.foreground_color));
            if (cell.background0_transparent) {
                QCOMPARE(qAlpha(background_pixel), 0);
            } else {
                QCOMPARE(qAlpha(background_pixel), 255);
                QCOMPARE(QColor::fromRgba(background_pixel), Palette::getColor(cell.background_color));
            }
        }

        const QRgb map_foreground_pixel = map_transparent.pixel(map_x, 0);
        const QRgb map_background_pixel = map_transparent.pixel(map_x + 1, 0);
        QCOMPARE(qAlpha(map_foreground_pixel), 255);
        QCOMPARE(QColor::fromRgba(map_foreground_pixel), Palette::getColor(cell.foreground_color));
        if (cell.background0_transparent) {
            QCOMPARE(qAlpha(map_background_pixel), 0);
        } else {
            QCOMPARE(qAlpha(map_background_pixel), 255);
            QCOMPARE(QColor::fromRgba(map_background_pixel), Palette::getColor(cell.background_color));
        }
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testActiveDocumentRelayCharacterModeChanged()
{
    auto doc_a = std::make_unique<State>();
    auto doc_b = std::make_unique<State>();

    ActiveDocumentRelay relay;
    QSignalSpy spy_char_mode(&relay, &ActiveDocumentRelay::characterModeChanged);
    QVERIFY(spy_char_mode.isValid());

    relay.setActiveState(doc_a.get());
    doc_a->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(
        spy_char_mode.first().at(0).value<State::CharacterMode>(),
        State::CHARACTER_MODE_EXTENDED_COLOR);

    // Mutating inactive doc_b must emit 0 characterModeChanged signals through the relay.
    spy_char_mode.clear();
    doc_b->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    doc_b->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spy_char_mode.count(), 0);

    // Switching active document forwards doc_b's transitions and isolates doc_a.
    relay.setActiveState(doc_b.get());
    doc_a->setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(spy_char_mode.count(), 0);

    doc_b->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spy_char_mode.count(), 1);
    QCOMPARE(
        spy_char_mode.first().at(0).value<State::CharacterMode>(),
        State::CHARACTER_MODE_EXTENDED_COLOR);
}

void TestStateAndCommands::testMultiMapNavigationInvariantsAndCopyReset()
{
    State state(QString(), QSize(4, 3));
    std::vector<State::MapBuffer> initial_maps = {
        State::MapBuffer(12U, 0x11U),
        State::MapBuffer(12U, 0x22U),
        State::MapBuffer(12U, 0x33U),
    };
    initial_maps[0][5] = 0x1AU;
    initial_maps[1][6] = 0x2BU;
    initial_maps[2][7] = 0x3CU;
    QVERIFY(state.replaceMaps(QSize(4, 3), initial_maps));
    state.clearUndoStack();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 0);

    QSignalSpy spy_index(&state, &State::mapIndexUpdated);
    QSignalSpy spy_content(&state, &State::mapContentUpdated);
    QSignalSpy spy_dirty(&state, &State::contentsChanged);

    // Switching tabs is view state only (no dirty flag / undo entry).
    state.setMapIndex(1);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(spy_index.count(), 1);
    QCOMPARE(spy_index.first().at(0).toInt(), 1);
    QCOMPARE(spy_content.count(), 1);
    QCOMPARE(spy_dirty.count(), 0);
    QVERIFY(!state.isModified());
    QVERIFY(state.undoStack()->isClean());
    QCOMPARE(state.map(), state.mapAt(1));

    // Idempotent no-op emits zero signals.
    state.setMapIndex(1);
    QCOMPARE(spy_index.count(), 1);
    QCOMPARE(spy_content.count(), 1);

    // Clamping on setMapIndex, mapAt, and getTileIndexFromMap.
    state.setMapIndex(-5);
    QCOMPARE(state.getMapIndex(), 0);
    state.setMapIndex(999);
    QCOMPARE(state.getMapIndex(), 2);
    QCOMPARE(state.mapAt(-1), state.mapAt(0));
    QCOMPARE(state.mapAt(999), state.mapAt(2));

    QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), static_cast<int>(0x1AU));
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(2, 1)), static_cast<int>(0x2BU));
    QCOMPARE(state.getTileIndexFromMap(2, QPoint(3, 1)), static_cast<int>(0x3CU));
    QCOMPARE(state.getTileIndexFromMap(-1, QPoint(0, 0)), 0);
    QCOMPARE(state.getTileIndexFromMap(3, QPoint(0, 0)), 0);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(4, 0)), 0);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, -1)), 0);

    // copyState() preserves all maps and clamped _mapIndex.
    State copy;
    copy.copyState(state);
    QCOMPARE(copy.getMapCount(), 3);
    QCOMPARE(copy.getMapIndex(), 2);
    QCOMPARE(copy.maps(), state.maps());

    // reset() resets to 1 zero-filled map at index 0 while preserving _mapSize.
    copy.reset();
    QCOMPARE(copy.getMapCount(), 1);
    QCOMPARE(copy.getMapIndex(), 0);
    QCOMPARE(copy.mapSize(), state.mapSize());
    QCOMPARE(copy.map(), State::MapBuffer(12U, 0x00U));

    // replaceMap() resets a multi-map State back to 1 map at index 0.
    QVERIFY(state.replaceMap(QSize(2, 2), State::MapBuffer { 1U, 2U, 3U, 4U }));
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapSize(), QSize(2, 2));

    // replaceMaps() validates inner buffer sizes and non-empty vector atomically.
    const std::vector<State::MapBuffer> two_maps = {
        State::MapBuffer(16U, 0x41U),
        State::MapBuffer(16U, 0x42U),
    };
    QVERIFY(!state.replaceMaps(QSize(4, 4), std::vector<State::MapBuffer> { }));
    QCOMPARE(state.getMapCount(), 1);
    QVERIFY(!state.replaceMaps(QSize(4, 4), { State::MapBuffer(16U, 0x01U), State::MapBuffer(15U, 0x02U) }));
    QCOMPARE(state.getMapCount(), 1);
    QVERIFY(state.replaceMaps(QSize(4, 4), two_maps));
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.maps(), two_maps);
}

void TestStateAndCommands::testAddDuplicateAndDeleteMapCommandsUndoRedo()
{
    State state(QString(), QSize(4, 3));
    QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, 0x11U)));
    state.mapPaint(QPoint(1, 1), 0x22, false);
    state.clearUndoStack();

    QSignalSpy spy_index(&state, &State::mapIndexUpdated);
    QSignalSpy spy_content(&state, &State::mapContentUpdated);
    QSignalSpy spy_dirty(&state, &State::contentsChanged);

    // 1. mapAdd() appends zero-filled Map 1 and selects it.
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), State::MapBuffer(12U, 0x00U));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), static_cast<int>(0x11U));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), static_cast<int>(0x22U));
    QCOMPARE(spy_index.count(), 1);
    QCOMPARE(spy_index.first().at(0).toInt(), 1);
    QCOMPARE(spy_content.count(), 1);
    QCOMPARE(spy_dirty.count(), 1);
    QVERIFY(state.isModified());

    // Paint Map 1, switch back to Map 0, and add Map 2 from Map 0.
    state.mapPaint(QPoint(0, 0), 0x33, false);
    state.setMapIndex(0);
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 2);

    // Undo mapAdd() -> restores _previousMapIndex (0), NOT count - 1!
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 0);

    // Redo mapAdd() -> restores Map 2 at index 2 and selects it.
    state.redo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 2);

    // 2. mapDuplicate() from Map 0 inserts exact clone at index 1 and shifts old Map 1 to index 2.
    state.setMapIndex(0);
    state.mapDuplicate();
    QCOMPARE(state.getMapCount(), 4);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), state.mapAt(0));
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(1, 1)), static_cast<int>(0x22U));
    QCOMPARE(state.getTileIndexFromMap(2, QPoint(0, 0)), static_cast<int>(0x33U));

    state.undo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), static_cast<int>(0x33U));

    state.redo();
    QCOMPARE(state.getMapCount(), 4);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), state.mapAt(0));

    // 3. mapDelete() on cloned Map 1 after mutating it, then on last map.
    state.mapPaint(QPoint(2, 2), 0x44, false);
    const State::MapBuffer deleted_middle_map = state.mapAt(1);
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), static_cast<int>(0x33U));

    state.setMapIndex(2);
    const State::MapBuffer deleted_last_map = state.mapAt(2);
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);

    // Undo both deletions -> exact buffers restored at original indices and selected.
    state.undo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 2);
    QCOMPARE(state.mapAt(2), deleted_last_map);

    state.undo();
    QCOMPARE(state.getMapCount(), 4);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), deleted_middle_map);

    // Deleting when only 1 map remains is a complete no-op.
    State single_state;
    single_state.clearUndoStack();
    QSignalSpy spy_single_index(&single_state, &State::mapIndexUpdated);
    QSignalSpy spy_single_content(&single_state, &State::mapContentUpdated);
    QSignalSpy spy_single_dirty(&single_state, &State::contentsChanged);
    single_state.mapDelete();
    QCOMPARE(single_state.getMapCount(), 1);
    QCOMPARE(single_state.undoStack()->count(), 0);
    QCOMPARE(spy_single_index.count(), 0);
    QCOMPARE(spy_single_content.count(), 0);
    QCOMPARE(spy_single_dirty.count(), 0);
}

void TestStateAndCommands::testMultiMapCapacityLimits255And64MiB()
{
    // 1. kMaxMaps = 255 enforcement.
    {
        State state;
        std::vector<State::MapBuffer> max_maps(
            static_cast<size_t>(State::kMaxMaps),
            State::MapBuffer(16U, 0x01U));
        QVERIFY(state.replaceMaps(QSize(4, 4), std::move(max_maps)));
        state.clearUndoStack();

        QCOMPARE(state.getMapCount(), 255);
        QVERIFY(!state.canAddMap());
        state.mapAdd();
        state.mapDuplicate();
        QCOMPARE(state.getMapCount(), 255);
        QCOMPARE(state.undoStack()->count(), 0);

        // 256 maps rejected atomically without mutating existing state.
        std::vector<State::MapBuffer> too_many_maps(256U, State::MapBuffer(16U, 0x02U));
        QVERIFY(!state.replaceMaps(QSize(4, 4), std::move(too_many_maps)));
        QCOMPARE(state.getMapCount(), 255);
        QCOMPARE(state.mapAt(0)[0], static_cast<uint16_t>(0x01U));

        // 255 * 4096 * 4096 overflows INT32_MAX if computed in 32-bit int; must return false cleanly.
        QVERIFY(!state.canResizeMapsTo(QSize(4096, 4096)));
    }

    // 2. kMaxTotalMapCells = 64 MiB exact boundary with 4 x 4096 x 4096 maps.
    {
        State state;
        constexpr size_t kPerMapCells = static_cast<size_t>(4096) * static_cast<size_t>(4096);
        std::vector<State::MapBuffer> four_huge_maps(4U, State::MapBuffer(kPerMapCells, 0x00U));
        QVERIFY(state.replaceMaps(QSize(4096, 4096), std::move(four_huge_maps)));
        state.clearUndoStack();

        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(4));
        QCOMPARE(state.colorMapAt(0).size(), kPerMapCells);
        QVERIFY(!state.canAddMap());
        QVERIFY(state.canResizeMapsTo(QSize(4096, 4096)));
        QVERIFY(!state.canResizeMapsTo(QSize(4096, 4097)));

        state.mapAdd();
        state.mapDuplicate();
        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.undoStack()->count(), 0);
    }

    // 3. Resize boundary checks (3 x 2x2 -> 4096x4096 allowed vs 5 x 2x2 -> 4096x4096 rejected).
    {
        State state;
        std::vector<State::MapBuffer> three_maps(3U, State::MapBuffer(4U, 0x03U));
        QVERIFY(state.replaceMaps(QSize(2, 2), std::move(three_maps)));
        QVERIFY(state.canResizeMapsTo(QSize(4096, 4096)));
    }

    {
        State state;
        std::vector<State::MapBuffer> five_maps(5U, State::MapBuffer(4U, 0x05U));
        QVERIFY(state.replaceMaps(QSize(2, 2), std::move(five_maps)));
        state.clearUndoStack();

        QVERIFY(!state.canResizeMapsTo(QSize(4096, 4096)));
        state.setMapSize(QSize(4096, 4096));
        QCOMPARE(state.mapSize(), QSize(2, 2));
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(state.mapAt(0)[0], static_cast<uint16_t>(0x05U));
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(5));
        QCOMPARE(state.colorMapAt(0).size(), static_cast<size_t>(4U));
        QCOMPARE(state.colorMapAt(0)[0], static_cast<uint8_t>(State::TILE_COLORS_DEFAULT));
    }
}

void TestStateAndCommands::testCrossMapUndoRedoAndPaintMapMergeGuard()
{
    State state(QString(), QSize(8, 8));
    QVERIFY(state.replaceMaps(
        QSize(8, 8),
        {
            State::MapBuffer(64U, 0x01U),
            State::MapBuffer(64U, 0x02U),
        }));
    state.clearUndoStack();

    // 1. PaintMapCommand::mergeWith() coalesces on same map, refuses across different _mapIndex.
    state.setMapIndex(0);
    state.mapPaint(QPoint(1, 1), 0x10, true);
    state.mapPaint(QPoint(2, 1), 0x10, true);
    QCOMPARE(state.undoStack()->count(), 1);

    state.setMapIndex(1);
    state.mapPaint(QPoint(1, 1), 0x10, true);
    QCOMPARE(state.undoStack()->count(), 2);

    // 2. FillMapCommand (Map 0), ClearMapCommand (Map 1), PasteCommand(MAP -> Map 1), PasteCommand(CHARS).
    state.setMapIndex(0);
    state.mapFill(QPoint(0, 0), 0x20); // fills Map 0 connected 0x01 cells with 0x20 (except (1,1) and (2,1) which are 0x10)
    const State::MapBuffer map0_after_fill = state.mapAt(0);

    state.setMapIndex(1);
    state.mapClear(0x30);
    const State::MapBuffer map1_after_clear = state.mapAt(1);

    ClipboardPayload map_payload { };
    map_payload.type = State::CopyRange::MAP;
    map_payload.offset = 0;
    map_payload.blockSize = 2;
    map_payload.skip = 0;
    map_payload.count = 2;
    map_payload.sourceRowWidth = 2;
    map_payload.mapCells = { 0x41U, 0x42U, 0x43U, 0x44U };
    state.paste(3 * 8 + 4, map_payload); // paste at (4, 3) on Map 1
    const State::MapBuffer map1_after_paste = state.mapAt(1);

    State::CharsetBuffer temp_charset = state.charset();
    temp_charset[0] = 0xAAU;
    ClipboardPayload chars_payload { };
    chars_payload.type = State::CopyRange::CHARS;
    chars_payload.offset = 0;
    chars_payload.blockSize = 1;
    chars_payload.skip = 0;
    chars_payload.count = 1;
    chars_payload.sourceRowWidth = 16;
    chars_payload.charset = temp_charset;
    chars_payload.tileColors = state.tileColors();
    state.paste(5, chars_payload);

    QCOMPARE(state.undoStack()->count(), 6);

    // Switch to Map 0 and undo step by step.
    state.setMapIndex(0);

    // Undo PasteCommand(CHARS) -> MUST NOT switch _mapIndex away from 0.
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0x00U));

    // Undo PasteCommand(MAP) -> MUST switch to Map 1 and restore map1_after_clear.
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1_after_clear);
    QCOMPARE(state.mapAt(0), map0_after_fill);

    // Undo ClearMapCommand (Map 1) while viewing Map 0.
    state.setMapIndex(0);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(1, 1)), static_cast<int>(0x10U));
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), static_cast<int>(0x02U));

    // Undo FillMapCommand (Map 0) while viewing Map 1.
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), static_cast<int>(0x01U));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), static_cast<int>(0x10U));

    // Undo PaintMapCommand (Map 1) while viewing Map 0.
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), State::MapBuffer(64U, 0x02U));

    // Undo PaintMapCommand (Map 0) while viewing Map 1.
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapAt(0), State::MapBuffer(64U, 0x01U));

    // Redo all 6 commands and verify exact cross-map restoration.
    state.setMapIndex(1);
    state.redo(); // PaintMapCommand (Map 0)
    QCOMPARE(state.getMapIndex(), 0);
    state.setMapIndex(0);
    state.redo(); // PaintMapCommand (Map 1)
    QCOMPARE(state.getMapIndex(), 1);
    state.redo(); // FillMapCommand (Map 0)
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapAt(0), map0_after_fill);
    state.redo(); // ClearMapCommand (Map 1)
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1_after_clear);
    state.setMapIndex(0);
    state.redo(); // PasteCommand(MAP -> Map 1)
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1_after_paste);
    state.setMapIndex(0);
    state.redo(); // PasteCommand(CHARS)
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xAAU));

    // 3. CutCommand (MAP vs CHARS) cross-map check.
    state.clearUndoStack();
    state.setMapIndex(1);
    State::CopyRange map_cut_range { };
    map_cut_range.type = State::CopyRange::MAP;
    map_cut_range.offset = 3 * 8 + 4;
    map_cut_range.blockSize = 2;
    map_cut_range.skip = 6;
    map_cut_range.count = 2;
    map_cut_range.sourceRowWidth = 8;
    state.cut(map_cut_range);

    state.setMapIndex(0);
    State::CopyRange char_cut_range { };
    char_cut_range.type = State::CopyRange::CHARS;
    char_cut_range.offset = 5;
    char_cut_range.blockSize = 1;
    char_cut_range.skip = 0;
    char_cut_range.count = 1;
    char_cut_range.sourceRowWidth = 16;
    state.cut(char_cut_range);

    // Undo CutCommand(CHARS) while viewing Map 1 -> stays on Map 1.
    state.setMapIndex(1);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xAAU));

    // Undo CutCommand(MAP) while viewing Map 0 -> switches to Map 1 and restores Map 1.
    state.setMapIndex(0);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1_after_paste);
}

void TestStateAndCommands::testSetMapSizeCommandMultiMapUndoRedo()
{
    State state(QString(), QSize(4, 3));
    std::vector<State::MapBuffer> original_maps(3U, State::MapBuffer(12U, 0U));
    for (size_t map_index = 0; map_index < 3U; ++map_index) {
        for (size_t i = 0; i < 12U; ++i) {
            original_maps[map_index][i] = static_cast<uint8_t>((map_index + 1U) * 16U + i);
        }
    }
    QVERIFY(state.replaceMaps(QSize(4, 3), original_maps));
    state.setMapIndex(1);
    state.clearUndoStack();

    QSignalSpy spy_size(&state, &State::mapSizeUpdated);
    QSignalSpy spy_dirty(&state, &State::contentsChanged);

    // Grow 4x3 -> 6x5.
    state.setMapSize(QSize(6, 5));
    QCOMPARE(state.mapSize(), QSize(6, 5));
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(spy_size.count(), 1);
    QCOMPARE(spy_dirty.count(), 1);
    for (int map_index = 0; map_index < 3; ++map_index) {
        const State::MapBuffer& map_buffer = state.mapAt(map_index);
        QCOMPARE(map_buffer.size(), static_cast<size_t>(30));
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 6; ++x) {
                const uint16_t expected = (x < 4 && y < 3)
                    ? original_maps[static_cast<size_t>(map_index)][static_cast<size_t>(y * 4 + x)]
                    : uint16_t { 0x00U };
                QCOMPARE(map_buffer[static_cast<size_t>(y * 6 + x)], expected);
            }
        }
    }
    const std::vector<State::MapBuffer> grown_maps = state.maps();

    // Shrink 6x5 -> 2x2.
    state.setMapSize(QSize(2, 2));
    QCOMPARE(state.mapSize(), QSize(2, 2));
    for (int map_index = 0; map_index < 3; ++map_index) {
        QCOMPARE(state.mapAt(map_index).size(), static_cast<size_t>(4));
    }
    const std::vector<State::MapBuffer> shrunk_maps = state.maps();

    // Undo shrink -> restores 6x5 bit-identically across all 3 maps.
    spy_size.clear();
    spy_dirty.clear();
    state.undo();
    QCOMPARE(state.mapSize(), QSize(6, 5));
    QCOMPARE(state.maps(), grown_maps);
    QCOMPARE(spy_size.count(), 1);
    QCOMPARE(spy_dirty.count(), 1);

    // Undo grow -> restores original 4x3 including cropped cells.
    spy_size.clear();
    spy_dirty.clear();
    state.undo();
    QCOMPARE(state.mapSize(), QSize(4, 3));
    QCOMPARE(state.maps(), original_maps);
    QCOMPARE(spy_size.count(), 1);
    QCOMPARE(spy_dirty.count(), 1);

    // Redo twice -> back to cropped 2x2 across all 3 maps.
    state.redo();
    state.redo();
    QCOMPARE(state.mapSize(), QSize(2, 2));
    QCOMPARE(state.maps(), shrunk_maps);
}

void TestStateAndCommands::testDocumentImageRendererAndExportPngMultiMap()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state(QString(), QSize(2, 2));
    state.resetCharsetBuffer();
    QVERIFY(state.setTilePropertiesDirect({ QSize(1, 1), 1 }));
    state.setPenColorDirect(State::PEN_BACKGROUND, 6U); // Pepto Blue
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // Pepto White

    // Tile 0: only pixel (0,0) foreground; Tile 1: solid foreground; Tile 2: only pixel (1,0) foreground.
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            state.tilePaint(1, QPoint(x, y), State::PEN_FOREGROUND, true);
        }
    }
    state.tilePaint(2, QPoint(1, 0), State::PEN_FOREGROUND, false);

    QVERIFY(state.replaceMaps(
        QSize(2, 2),
        {
            State::MapBuffer(4U, 0U),
            State::MapBuffer(4U, 1U),
            State::MapBuffer(4U, 2U),
        }));
    state.setMapIndex(1);

    const QImage image0 = DocumentImageRenderer::renderMap(state, 0, false);
    const QImage image1 = DocumentImageRenderer::renderMap(state, 1, false);
    const QImage image2 = DocumentImageRenderer::renderMap(state, 2, false);
    const QImage active_image = DocumentImageRenderer::renderMap(state, false);

    QVERIFY(image0 != image1);
    QVERIFY(image1 != image2);
    QVERIFY(image0 != image2);
    QCOMPARE(active_image, image1);

    // Out-of-range mapIndex clamps cleanly to [0, getMapCount() - 1] without crash/UB.
    const QImage out_of_bounds_high_image = DocumentImageRenderer::renderMap(state, 99, false);
    const QImage out_of_bounds_low_image = DocumentImageRenderer::renderMap(state, -1, false);
    QCOMPARE(out_of_bounds_high_image.size(), QSize(16, 16));
    QCOMPARE(out_of_bounds_low_image.size(), QSize(16, 16));
    QCOMPARE(out_of_bounds_high_image, image2);
    QCOMPARE(out_of_bounds_low_image, image0);

    // exportAllMaps = true writes world-charset.png + world-map01..03.png (and NOT world-map.png).
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("world.png"));
        QVERIFY(state.exportPNG(base_path, /*exportTileset=*/true, /*exportMap=*/true, /*transparent=*/false, /*exportAllMaps=*/true).isOk());

        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-charset.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("world-map.png"))));
        for (int i = 0; i < 3; ++i) {
            const QString map_path = temp_dir.filePath(QStringLiteral("world-map0%1.png").arg(i + 1));
            QVERIFY(QFileInfo::exists(map_path));
            QImage loaded;
            QVERIFY(loaded.load(map_path));
            QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, i, false));
        }
    }

    // exportAllMaps = false writes ONLY single-map.png matching active map index 1.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("single.png"));
        QVERIFY(state.exportPNG(base_path, /*exportTileset=*/false, /*exportMap=*/true, /*transparent=*/true, /*exportAllMaps=*/false).isOk());

        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("single-map.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("single-map01.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("single-map02.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("single-map03.png"))));

        QImage loaded;
        QVERIFY(loaded.load(temp_dir.filePath(QStringLiteral("single-map.png"))));
        QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, 1, true));
    }

    // Single-map State with exportAllMaps = true writes one-map.png (NOT one-map01.png).
    {
        State single_map_state;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("one.png"));
        QVERIFY(single_map_state.exportPNG(base_path, /*exportTileset=*/false, /*exportMap=*/true, /*transparent=*/false, /*exportAllMaps=*/true).isOk());
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("one-map.png"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("one-map01.png"))));
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testColorMapsMultiMapLifecycleAndValidation()
{
    State state(QString(), QSize(3, 2));

    // Default color map initialization + accessor/OOB semantics.
    QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
    QCOMPARE(state.colorMap(), state.getColorMapBuffer());
    QCOMPARE(state.colorMapAt(-5), state.colorMapAt(0));
    QCOMPARE(state.colorMapAt(999), state.colorMapAt(0));
    QCOMPARE(state.getColorFromMap(QPoint(-1, 0)), static_cast<int>(State::TILE_COLORS_DEFAULT));
    QCOMPARE(state.getColorFromMap(99, QPoint(0, 0)), static_cast<int>(State::TILE_COLORS_DEFAULT));

    // Explicit replaceMap masks & 0x0FU and rejects mismatched non-empty color buffer atomically.
    State::MapBuffer tiles0 = { 1U, 2U, 3U, 4U, 5U, 6U };
    State::ColorMapBuffer colors0 = { 0xF1U, 0x82U, 0x03U, 0x14U, 0x0EU, 0xFFU };
    QVERIFY(state.replaceMap(QSize(3, 2), tiles0, colors0));
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 1);
    QCOMPARE(state.getColorFromMap(QPoint(1, 0)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 15);
    QVERIFY(!state.replaceMap(QSize(3, 2), tiles0, State::ColorMapBuffer(5U, 1U)));
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 1);

    // Multi-map replaceMaps + assignImportedBuffers: default empty synthesizes TILE_COLORS_DEFAULT,
    // mismatched color count/size fails atomically without mutating state.
    QVERIFY(state.replaceMaps(
        QSize(3, 2),
        { tiles0, State::MapBuffer(6U, 9U) },
        { colors0, State::ColorMapBuffer { 0U, 1U, 2U, 3U, 4U, 5U } }));
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.colorMapAt(0)[5], static_cast<uint8_t>(15U));
    QCOMPARE(state.colorMapAt(1)[0], static_cast<uint8_t>(0U));
    QVERIFY(!state.replaceMaps(
        QSize(3, 2),
        { tiles0, State::MapBuffer(6U, 9U) },
        { colors0 })); // 1 color map for 2 tile maps rejected
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.colorMapAt(1)[0], static_cast<uint8_t>(0U));

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
    QVERIFY(state.assignImportedBuffers(charset, tile_colors, QSize(3, 2), tiles0));
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.colorMap(), State::ColorMapBuffer(6U, State::TILE_COLORS_DEFAULT));

    // mapAdd appends TILE_COLORS_DEFAULT, mapDuplicate clones exact _colorMaps[src], mapDelete erases both.
    QVERIFY(state.replaceMap(QSize(3, 2), tiles0, colors0));
    state.clearUndoStack();
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(6U, State::TILE_COLORS_DEFAULT));

    state.setMapIndex(0);
    state.mapDuplicate();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.colorMapAt(1), state.colorMapAt(0));

    state.mapDelete();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.colorMapAt(0), (State::ColorMapBuffer { 1U, 2U, 3U, 4U, 14U, 15U }));

    // Undo Delete -> Duplicate -> Add restores _colorMaps and _mapIndex identically.
    state.undo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.colorMapAt(1), state.colorMapAt(0));

    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 0);

    state.undo();
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.getMapIndex(), 0);

    state.redo();
    state.redo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.colorMapAt(1), state.colorMapAt(0));

    // copyState deep-copies _colorMaps; reset() resets _colorMaps to 1 TILE_COLORS_DEFAULT buffer.
    State copy;
    copy.copyState(state);
    QCOMPARE(copy.colorMaps(), state.colorMaps());
    copy.reset();
    QCOMPARE(copy.colorMaps().size(), static_cast<size_t>(1));
    QCOMPARE(copy.colorMap(), State::ColorMapBuffer(6U, State::TILE_COLORS_DEFAULT));
}

void TestStateAndCommands::testSetMapSizeCommandColorMapGrowthAndShrink()
{
    State state(QString(), QSize(4, 3));
    std::vector<State::MapBuffer> original_maps(3U, State::MapBuffer(12U, 0U));
    std::vector<State::ColorMapBuffer> original_color_maps(3U, State::ColorMapBuffer(12U, 0U));
    for (size_t map_index = 0U; map_index < 3U; ++map_index) {
        for (size_t i = 0U; i < 12U; ++i) {
            original_maps[map_index][i] = static_cast<uint16_t>((map_index * 20U + i + 1U) & 0xFFU);
            original_color_maps[map_index][i] = static_cast<uint8_t>((map_index * 5U + i) & 0x0FU);
        }
    }
    QVERIFY(state.replaceMaps(QSize(4, 3), original_maps, original_color_maps));
    state.setMapIndex(1);
    state.clearUndoStack();

    // Grow 4x3 -> 6x5: newly grown color cells MUST be TILE_COLORS_DEFAULT (11U), never 0U.
    state.setMapSize(QSize(6, 5));
    QCOMPARE(state.mapSize(), QSize(6, 5));
    for (int map_index = 0; map_index < 3; ++map_index) {
        const State::ColorMapBuffer& color_buffer = state.colorMapAt(map_index);
        QCOMPARE(color_buffer.size(), static_cast<size_t>(30));
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 6; ++x) {
                const uint8_t expected_color = (x < 4 && y < 3)
                    ? original_color_maps[static_cast<size_t>(map_index)][static_cast<size_t>(y * 4 + x)]
                    : State::TILE_COLORS_DEFAULT;
                QCOMPARE(color_buffer[static_cast<size_t>(y * 6 + x)], expected_color);
            }
        }
    }
    const std::vector<State::ColorMapBuffer> grown_color_maps = state.colorMaps();

    // Shrink 6x5 -> 2x2: crops color cells cleanly.
    state.setMapSize(QSize(2, 2));
    for (int map_index = 0; map_index < 3; ++map_index) {
        QCOMPARE(state.colorMapAt(map_index).size(), static_cast<size_t>(4));
    }
    const std::vector<State::ColorMapBuffer> shrunk_color_maps = state.colorMaps();

    // Undo twice restores grown 6x5 and original 4x3 cropped colors bit-identically.
    state.undo();
    QCOMPARE(state.colorMaps(), grown_color_maps);
    state.undo();
    QCOMPARE(state.colorMaps(), original_color_maps);

    // Redo twice returns to 2x2 cropped colors.
    state.redo();
    QCOMPARE(state.colorMaps(), grown_color_maps);
    state.redo();
    QCOMPARE(state.colorMaps(), shrunk_color_maps);
}

void TestStateAndCommands::testMapPaintFillAndClearDeterministicPenRedo()
{
    State state(QString(), QSize(6, 5));
    State::MapBuffer initial_tiles(30U, 0x01U);
    // Vertical wall of tile 0x09 at x == 3 separating left (0..2) from right (4..5).
    for (int y = 0; y < 5; ++y) {
        initial_tiles[static_cast<size_t>(y * 6 + 3)] = 0x09U;
    }
    const State::ColorMapBuffer initial_colors(30U, 2U);
    QVERIFY(state.replaceMap(QSize(6, 5), initial_tiles, initial_colors));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 4U);
    state.clearUndoStack();

    // 1. Mergeable PaintMapCommand stroke (1,1) -> (2,1) -> (1,1): writes tiles & color 4U.
    state.mapPaint(QPoint(1, 1), 0x10, true);
    state.mapPaint(QPoint(2, 1), 0x10, true);
    state.mapPaint(QPoint(1, 1), 0x10, true);
    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 2);

    // Merge guard: refuses when PEN_FOREGROUND changes (4 -> 7) or mode changes (PER_CHAR -> GLOBAL).
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U);
    state.mapPaint(QPoint(2, 2), 0x10, true);
    QCOMPARE(state.undoStack()->count(), 2);
    state.undo();
    state.setPenColorDirect(State::PEN_FOREGROUND, 4U);
    QCOMPARE(state.undoStack()->index(), 1);

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.mapPaint(QPoint(2, 2), 0x10, true);
    QCOMPARE(state.undoStack()->count(), 2);
    state.undo();
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(state.undoStack()->index(), 1);

    // 2. FillMapCommand at (0, 0) with 0x05: fills left side to 4U, leaves wall & right side at 2U.
    state.mapFill(QPoint(0, 0), 0x05);
    QCOMPARE(state.undoStack()->count(), 2);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(3, 0)), 2); // wall untouched
    QCOMPARE(state.getColorFromMap(QPoint(4, 0)), 2); // right side untouched
    const State::ColorMapBuffer colors_after_fill = state.colorMap();

    // 3. ClearMapCommand(0x20): fills all tiles with 0x20 and all colors with 4U.
    state.mapClear(0x20);
    QCOMPARE(state.undoStack()->count(), 3);
    QCOMPARE(state.colorMap(), State::ColorMapBuffer(30U, 4U));

    // Deterministic Undo -> Change Pen (4U -> 13U) -> Redo: MUST replay 4U, never 13U!
    state.undo();
    QCOMPARE(state.colorMap(), colors_after_fill);
    state.undo();
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 4);
    state.undo();
    QCOMPARE(state.colorMap(), initial_colors);

    state.setPenColorDirect(State::PEN_FOREGROUND, 13U);

    state.redo();
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 4);
    state.redo();
    QCOMPARE(state.colorMap(), colors_after_fill);
    state.redo();
    QCOMPARE(state.colorMap(), State::ColorMapBuffer(30U, 4U));

    // 4. Repeat in FOREGROUND_COLOR_GLOBAL: _colorMaps MUST remain untouched even if switched to PER_CHAR before redo().
    QVERIFY(state.replaceMap(QSize(6, 5), initial_tiles, initial_colors));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);
    state.clearUndoStack();

    state.mapPaint(QPoint(1, 1), 0x10, true);
    state.mapFill(QPoint(0, 0), 0x05);
    state.mapClear(0x20);
    QCOMPARE(state.colorMap(), initial_colors);

    state.undo();
    state.undo();
    state.undo();
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.redo();
    state.redo();
    state.redo();
    QCOMPARE(state.colorMap(), initial_colors);
}

void TestStateAndCommands::testPaintColorMapCommandRectangularAndCrossMapUndoRedo()
{
    State state(QString(), QSize(8, 6));
    const State::MapBuffer map0_tiles(48U, 0x01U);
    const State::MapBuffer map1_tiles(48U, 0x07U);
    const State::ColorMapBuffer map0_colors(48U, 3U);
    const State::ColorMapBuffer map1_colors(48U, 5U);
    QVERIFY(state.replaceMaps(QSize(8, 6), { map0_tiles, map1_tiles }, { map0_colors, map1_colors }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setMapIndex(1);
    state.clearUndoStack();

    QSignalSpy spy_content(&state, &State::mapContentUpdated);
    QSignalSpy spy_changed(&state, &State::contentsChanged);

    // Inverted QRect(6, 5, -4, -4) normalizes via QRect::normalized() to (2..5, 1..4) and masks 0x1E -> 14.
    state.colorMapPaint(QRect(6, 5, -4, -4), 0x1E);
    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(spy_content.count(), 1);
    QCOMPARE(spy_changed.count(), 1);
    for (int y = 0; y < 6; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int expected = (x >= 2 && x <= 5 && y >= 1 && y <= 4) ? 14 : 5;
            QCOMPARE(state.getColorFromMap(1, QPoint(x, y)), expected);
        }
    }

    // Completely OOB or already-matching color regions push ZERO undo commands.
    state.colorMapPaint(QRect(-5, -5, 2, 2), 9);
    state.colorMapPaint(QPoint(-1, 0), 9);
    state.colorMapPaint(QRect(2, 1, 4, 4), 14);
    QCOMPARE(state.undoStack()->count(), 1);

    // Partially OOB rect clamps cleanly to map bounds.
    state.colorMapPaint(QRect(6, 4, 10, 10), 8);
    QCOMPARE(state.undoStack()->count(), 2);
    QCOMPARE(state.getColorFromMap(1, QPoint(6, 4)), 8);
    QCOMPARE(state.getColorFromMap(1, QPoint(7, 5)), 8);

    // Successive single-cell clicks with different colors do NOT merge.
    state.colorMapPaint(QPoint(0, 0), 1);
    state.colorMapPaint(QPoint(0, 0), 2);
    QCOMPARE(state.undoStack()->count(), 4);
    QCOMPARE(state.getColorFromMap(1, QPoint(0, 0)), 2);

    // Cross-map undo/redo: switch to Map 0, undo all 4 commands -> switches back to Map 1, restores colors, leaves tiles untouched.
    state.setMapIndex(0);
    spy_content.clear();
    spy_changed.clear();
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getColorFromMap(1, QPoint(0, 0)), 1);
    QCOMPARE(spy_content.count(), 1);
    QCOMPARE(spy_changed.count(), 1);
    state.undo();
    state.undo();
    state.undo();
    QCOMPARE(state.colorMapAt(1), map1_colors);
    QCOMPARE(state.colorMapAt(0), map0_colors);
    QCOMPARE(state.mapAt(1), map1_tiles);

    // Switch to Map 0, redo -> switches back to Map 1 and re-applies.
    state.setMapIndex(0);
    state.redo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getColorFromMap(1, QPoint(2, 1)), 14);
    QCOMPARE(state.getColorFromMap(1, QPoint(5, 4)), 14);
    QCOMPARE(state.colorMapAt(0), map0_colors);
}

void TestStateAndCommands::testTileAtlasCachePerCharLayersAndGlobalFgIsolation()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 3U); // Cyan
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 4U); // Purple
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White

    // Glyph 1 & tile 5: solid foreground pixels (0xFF).
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            state.tilePaint(1, QPoint(x, y), State::PEN_FOREGROUND, true);
            state.tilePaint(5, QPoint(x, y), State::PEN_FOREGROUND, true);
        }
    }

    TileAtlasCache cache;
    cache.sync(state);

    // sync(state) must NOT eagerly allocate any of the 16 per-color layers.
    for (int color_index = 0; color_index < 16; ++color_index) {
        QVERIFY(!cache.isColorLayerInitialized(color_index));
    }

    // Requesting layer 2 materializes ONLY layer 2 with exact Pepto Red foreground pixels.
    const QImage& layer2 = cache.atlasImageForColor(state, 2);
    QVERIFY(cache.isColorLayerInitialized(2));
    for (int color_index = 0; color_index < 16; ++color_index) {
        if (color_index != 2) {
            QVERIFY(!cache.isColorLayerInitialized(color_index));
        }
    }
    const QRect tile5_rect = cache.sourceRectForTile(5);
    QCOMPARE(layer2.pixelColor(tile5_rect.topLeft()), Palette::getColor(2));

    // OOB color args mask & 0x0F (-1 -> 15, 18 -> 2).
    const QImage& layer15 = cache.atlasImageForColor(state, -1);
    QVERIFY(cache.isColorLayerInitialized(15));
    QCOMPARE(layer15.pixelColor(tile5_rect.topLeft()), Palette::getColor(15));
    QCOMPARE(cache.atlasImageForColor(state, 18).cacheKey(), layer2.cacheKey());

    // Multicolor bit-3 (< 8 vs >= 8) in layer 10 (Light Red, bit3=1 -> 2bpp) vs layer 4 (bit3=0 -> Hi-Res).
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 9U); // >= 8 so tilePaint writes 2bpp MC pairs
    state.tilePaint(2, QPoint(0, 0), State::PEN_MULTICOLOR1, false); // bit-pair 01 at x=0..1
    state.tilePaint(2, QPoint(2, 0), State::PEN_FOREGROUND, false); // bit-pair 11 at x=2..3
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // restore White before sync()
    cache.markTileDirty(2);
    cache.sync(state);
    const QImage& layer10 = cache.atlasImageForColor(state, 10);
    const QImage& layer4 = cache.atlasImageForColor(state, 4);
    const QRect tile2_rect = cache.sourceRectForTile(2);
    QCOMPARE(layer10.pixelColor(tile2_rect.topLeft()), Palette::getColor(3)); // MC1 Cyan
    QCOMPARE(layer10.pixelColor(tile2_rect.topLeft() + QPoint(2, 0)), Palette::getColor(2)); // 10 & 7 == 2
    QCOMPARE(layer4.pixelColor(tile2_rect.topLeft()), Palette::getColor(0)); // < 8 -> Hi-Res bit-pair 01 => bit1=0 (x=0), bit0=1 (x=1)
    QCOMPARE(layer4.pixelColor(tile2_rect.topLeft() + QPoint(1, 0)), Palette::getColor(4));

    // Critical PEN_FOREGROUND isolation: changing PEN_FOREGROUND updates base atlasImage()
    // WITHOUT invalidating or re-rasterizing already-cached color layer 2!
    const QImage layer2_snapshot = cache.atlasImageForColor(state, 2);
    const qint64 layer2_key_before = layer2_snapshot.cacheKey();
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U); // Yellow
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile5_rect.topLeft()), Palette::getColor(7));
    QCOMPARE(cache.atlasImageForColor(state, 2).cacheKey(), layer2_key_before);

    // Painting tile 1 in ECM propagates dirty bit to ECM alias tile 65 inside initialized layer 2.
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    cache.sync(state);
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(65).topLeft()), Palette::getColor(2));
    state.tilePaint(1, QPoint(0, 0), State::PEN_BACKGROUND, false);
    cache.markTileDirty(1);
    cache.sync(state);
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(65).topLeft()), Palette::getColor(3)); // bank 1 BG = PEN_MULTICOLOR1 (3)

    // Exiting PER_CHAR mode frees all 16 per-color layers cleanly.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    cache.sync(state);
    for (int color_index = 0; color_index < 16; ++color_index) {
        QVERIFY(!cache.isColorLayerInitialized(color_index));
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testDocumentImageRendererPerCharHiResMulticolorAndEcm()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    // 1. Hi-Res 1x1 & 2x2: same tile rendered with different per-cell colors,
    //    while renderTileset() / renderCharset() continue using PEN_FOREGROUND.
    {
        State state(QString(), QSize(2, 1));
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 7U); // Yellow for charset/tileset

        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                state.tilePaint(1, QPoint(x, y), State::PEN_FOREGROUND, true);
            }
        }
        QVERIFY(state.replaceMap(QSize(2, 1), { 1U, 1U }, { 1U, 2U }));

        const QImage map_image = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(map_image.size(), QSize(32, 16));
        QCOMPARE(map_image.pixelColor(0, 0), Palette::getColor(1));
        QCOMPARE(map_image.pixelColor(15, 15), Palette::getColor(1));
        QCOMPARE(map_image.pixelColor(16, 0), Palette::getColor(2));
        QCOMPARE(map_image.pixelColor(31, 15), Palette::getColor(2));

        const QImage tileset_image = DocumentImageRenderer::renderTileset(state, false);
        QCOMPARE(tileset_image.pixelColor(16, 0), Palette::getColor(7));
        const QImage charset_image = DocumentImageRenderer::renderCharset(state, false);
        QCOMPARE(charset_image.pixelColor(4 * 8, 0), Palette::getColor(7));
    }

    // 2. Multicolor bit-3 per-cell mixing with byte 0xE4 (11 10 01 00):
    //    (0,0) color 5 (<8 -> Hi-Res 1bpp), (1,0) color 13 (>=8 -> MC 2bpp, fg = 13 & 7 = 5).
    {
        State state(QString(), QSize(2, 1));
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 3U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 4U);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        charset[0] = 0xE4U; // bits: 1 1 1 0 0 1 0 0 -> MC pairs: 11, 10, 01, 00
        state.setCharsetBytes(charset.data(), charset.size());
        QVERIFY(state.replaceMap(QSize(2, 1), { 0U, 0U }, { 5U, 13U }));

        const QImage map_image = DocumentImageRenderer::renderMap(state, false);
        // Cell (0,0) Hi-Res 1bpp with color 5: bits 7,6,5,2 set -> fg=5, others bg=0.
        QCOMPARE(map_image.pixelColor(0, 0), Palette::getColor(5));
        QCOMPARE(map_image.pixelColor(3, 0), Palette::getColor(0));
        QCOMPARE(map_image.pixelColor(5, 0), Palette::getColor(5));
        // Cell (1,0) Multicolor 2bpp with color 13 (fg=5):
        QCOMPARE(map_image.pixelColor(8 + 0, 0), Palette::getColor(5)); // pair 11 -> fg (5)
        QCOMPARE(map_image.pixelColor(8 + 2, 0), Palette::getColor(4)); // pair 10 -> MC2 (4)
        QCOMPARE(map_image.pixelColor(8 + 4, 0), Palette::getColor(3)); // pair 01 -> MC1 (3)
        QCOMPARE(map_image.pixelColor(8 + 6, 0), Palette::getColor(0)); // pair 00 -> BG (0)
    }

    // 3. Extended Color Mode (ECM) + multi-map PNG export parity.
    {
        State state(QString(), QSize(2, 1));
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BG0, 1U);
        state.setPenColorDirect(State::PEN_BG1, 2U);
        state.setPenColorDirect(State::PEN_BG2, 3U);
        state.setPenColorDirect(State::PEN_BG3, 4U);

        // Glyph 1: pixel (0,0) = FG, pixel (1,0) = BG.
        state.tilePaint(1, QPoint(0, 0), State::PEN_FOREGROUND, false);
        QVERIFY(state.replaceMaps(
            QSize(2, 1),
            { { 65U, 193U }, { 193U, 65U } },
            { { 7U, 10U }, { 12U, 6U } }));

        const QImage map0_image = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(map0_image.pixelColor(0, 0), Palette::getColor(7)); // char 65 FG = 7
        QCOMPARE(map0_image.pixelColor(1, 0), Palette::getColor(2)); // char 65 bank 1 BG = 2
        QCOMPARE(map0_image.pixelColor(8, 0), Palette::getColor(10)); // char 193 FG = 10
        QCOMPARE(map0_image.pixelColor(9, 0), Palette::getColor(4)); // char 193 bank 3 BG = 4

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        QVERIFY(state.exportPNG(temp_dir.filePath(QStringLiteral("world.png")), false, true, false, true).isOk());
        for (int i = 0; i < 2; ++i) {
            QImage loaded;
            QVERIFY(loaded.load(temp_dir.filePath(QStringLiteral("world-map0%1.png").arg(i + 1))));
            QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, i, false));
        }
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testFillMapRectCommandUndoRedoAndMultiMap()
{
    State state(QString(), QSize(5, 4));
    state.resetCharsetBuffer();

    State::MapBuffer map0(20U, 1U);
    State::MapBuffer map1(20U, 2U);
    State::ColorMapBuffer color0(20U, 3U);
    State::ColorMapBuffer color1(20U, 4U);
    QVERIFY(state.replaceMaps(QSize(5, 4), { map0, map1 }, { color0, color1 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U);
    state.clearUndoStack();

    // Out-of-bounds region is a complete no-op and pushes no undo entry.
    state.mapFillRect(QRect(10, 10, 2, 2), 0x20);
    QCOMPARE(state.undoStack()->count(), 0);

    // Unnormalized & partially out-of-bounds rectangle on map 1 should clip cleanly.
    state.setMapIndex(1);
    state.mapFillRect(QRect(QPoint(3, 2), QPoint(6, 5)), 0x20);
    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(state.undoStack()->undoText(), QStringLiteral("Clear Map Region"));

    // Inside clipped [3..4] x [2..3]: tile = 0x20, color = 7. Outside: untouched.
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(2, 2)), 2);
    QCOMPARE(state.getColorFromMap(1, QPoint(2, 2)), 4);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 1)), 2);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 2)), 0x20);
    QCOMPARE(state.getColorFromMap(1, QPoint(3, 2)), 7);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(4, 3)), 0x20);
    QCOMPARE(state.getColorFromMap(1, QPoint(4, 3)), 7);

    // Switch to map 0 and change foreground pen, then undo -> must switch back to map 1
    // and restore original tiles and colors without touching map 0.
    state.setMapIndex(0);
    state.setPenColorDirect(State::PEN_FOREGROUND, 12U);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 2)), 2);
    QCOMPARE(state.getColorFromMap(1, QPoint(3, 2)), 4);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(4, 3)), 2);
    QCOMPARE(state.getColorFromMap(1, QPoint(4, 3)), 4);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 2)), 1);

    // Redo must re-apply the captured foreground color (7) rather than the later pen (12).
    state.setMapIndex(0);
    state.redo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 2)), 0x20);
    QCOMPARE(state.getColorFromMap(1, QPoint(3, 2)), 7);

    // Repeating mapFillRect with identical tile and active pen color on map 1 is a no-op.
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U);
    state.mapFillRect(QRect(3, 2, 2, 2), 0x20);
    QCOMPARE(state.undoStack()->count(), 1);
}

void TestStateAndCommands::testTileLayoutModeTransitionsAndSetTilePropertiesUndoRedo()
{
    // 1. Validation rejections for Arbitrary & invalid layoutMode.
    {
        State state;
        QVERIFY(!state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 0 }));
        QVERIFY(!state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1025 }));
        QVERIFY(!state.setTilePropertiesDirect({ QSize(2, 2), 2, State::TILE_LAYOUT_ARBITRARY, 10 }));
        // Use valid stride (16 >= tile width 2) so invalid enumerator 3 exercises the fallback reject.
        QVERIFY(!state.setTilePropertiesDirect(
            { QSize(2, 2), 16, static_cast<State::TileLayoutMode>(3), 10 }));
        // Also verify TILE_LAYOUT_FORMULA_SHEET (2) rejects stride < tile width and accepts valid stride.
        QVERIFY(!state.setTilePropertiesDirect(
            { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA_SHEET, 0 }));
        QVERIFY(state.setTilePropertiesDirect(
            { QSize(2, 2), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 }));
        QVERIFY(state.setTilePropertiesDirect({ QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 256);
    }

    // 2. Formula (2x2, interleaved=1) -> Arbitrary (2x2, 300): seeds 0..63 & zero-pads 64..299.
    State state(QString(), QSize(4, 1));
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 10U, 50U, 63U }));
    state.clearUndoStack();

    const uint64_t revision_before = state.tileTableRevision();
    state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
    QVERIFY(state.isArbitraryTileLayout());
    QCOMPARE(state.maxTiles(), 300);
    QCOMPARE(state.tileTable().size(), static_cast<size_t>(300 * 4));
    QVERIFY(state.tileTableRevision() > revision_before);

    for (int tile_index = 0; tile_index < 64; ++tile_index) {
        QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), tile_index * 4 + 0);
        QCOMPARE(state.getTileCharIndex(tile_index, 1, 0), tile_index * 4 + 1);
        QCOMPARE(state.getTileCharIndex(tile_index, 0, 1), tile_index * 4 + 2);
        QCOMPARE(state.getTileCharIndex(tile_index, 1, 1), tile_index * 4 + 3);
    }
    for (int tile_index = 64; tile_index < 300; ++tile_index) {
        QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), 0);
        QCOMPARE(state.getTileCharIndex(tile_index, 1, 1), 0);
    }

    // 3. Arbitrary (2x2, 300) -> Arbitrary (3x3, 400): re-strides top-left 2x2 overlap and zero-pads new cells.
    const std::vector<uint16_t> table2x2_300 = state.tileTable();
    state.setTileProperties({ QSize(3, 3), 1, State::TILE_LAYOUT_ARBITRARY, 400 });
    QCOMPARE(state.maxTiles(), 400);
    QCOMPARE(state.tileTable().size(), static_cast<size_t>(400 * 9));
    QCOMPARE(state.getTileCharIndex(5, 0, 0), 20);
    QCOMPARE(state.getTileCharIndex(5, 1, 0), 21);
    QCOMPARE(state.getTileCharIndex(5, 0, 1), 22);
    QCOMPARE(state.getTileCharIndex(5, 1, 1), 23);
    QCOMPARE(state.getTileCharIndex(5, 2, 0), 0);
    QCOMPARE(state.getTileCharIndex(5, 0, 2), 0);
    QCOMPARE(state.getTileCharIndex(5, 2, 2), 0);
    QCOMPARE(state.getTileCharIndex(399, 0, 0), 0);

    state.undo();
    QCOMPARE(state.tileProperties().size, QSize(2, 2));
    QCOMPARE(state.maxTiles(), 300);
    QCOMPARE(state.tileTable(), table2x2_300);

    // 4. Shrinking Arbitrary (300 -> 200) clamps map cells >= 200 and undo restores high cells + table.
    QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 255U, 256U, 299U }));
    state.clearUndoStack();
    {
        QSignalSpy spy_map(&state, &State::mapContentUpdated);
        state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 200 });
        QCOMPARE(state.maxTiles(), 200);
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 199U, 199U, 199U }));
        QVERIFY(spy_map.count() >= 1);

        state.undo();
        QCOMPARE(state.maxTiles(), 300);
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 255U, 256U, 299U }));
        QCOMPARE(state.tileTable(), table2x2_300);
    }

    // 5. Arbitrary (2x2, 300) -> Formula (2x2, interleaved=1): clamps map cells >= 64 to 63, clears _tileTable, undo restores both!
    {
        QSignalSpy spy_map(&state, &State::mapContentUpdated);
        state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 64);
        QVERIFY(state.tileTable().empty());
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 63U, 63U, 63U }));
        QVERIFY(spy_map.count() >= 1);

        state.undo();
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 300);
        QCOMPARE(state.tileTable(), table2x2_300);
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 255U, 256U, 299U }));
    }
}

void TestStateAndCommands::testSetTileCharCommandCoalescingAndReverseUndo()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
    state.clearUndoStack();

    const int tile_index = 3;
    state.setTileCharIndex(tile_index, 0, 0, 0x05, false);
    state.clearUndoStack();
    QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), 0x05);

    // No-op when setting identical char or out-of-bounds tile/subcell/char.
    state.setTileCharIndex(tile_index, 0, 0, 0x05, false);
    state.setTileCharIndex(-1, 0, 0, 0x10, false);
    state.setTileCharIndex(10, 0, 0, 0x10, false);
    state.setTileCharIndex(tile_index, 2, 0, 0x10, false);
    state.setTileCharIndex(tile_index, 0, 2, 0x10, false);
    state.setTileCharIndex(tile_index, 0, 0, 256, false);
    QCOMPARE(state.undoStack()->count(), 0);

    QSignalSpy spy_composition(&state, &State::tileCompositionUpdated);
    const uint64_t revision0 = state.tileTableRevision();

    // Coalesced stroke revisiting (0, 0): 0x05 -> 0x10 -> (1,0)=0x11 -> (0,0)=0x22.
    state.setTileCharIndex(tile_index, 0, 0, 0x10, false);
    const uint64_t revision1 = state.tileTableRevision();
    QVERIFY(revision1 > revision0);
    state.setTileCharIndex(tile_index, 1, 0, 0x11, true);
    const uint64_t revision2 = state.tileTableRevision();
    QVERIFY(revision2 > revision1);
    state.setTileCharIndex(tile_index, 0, 0, 0x22, true);
    const uint64_t revision3 = state.tileTableRevision();
    QVERIFY(revision3 > revision2);

    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), 0x22);
    QCOMPARE(state.getTileCharIndex(tile_index, 1, 0), 0x11);
    QCOMPARE(spy_composition.count(), 3);
    QCOMPARE(spy_composition.at(0).at(0).toInt(), tile_index);

    // Reverse-order undo MUST restore (0, 0) to 0x05 (NOT intermediate 0x10!) and (1, 0) to 0x00.
    state.undo();
    QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), 0x05);
    QCOMPARE(state.getTileCharIndex(tile_index, 1, 0), 0x00);

    state.redo();
    QCOMPARE(state.getTileCharIndex(tile_index, 0, 0), 0x22);
    QCOMPARE(state.getTileCharIndex(tile_index, 1, 0), 0x11);

    // Subsequent discrete click (mergeable=false) does NOT merge into prior drag command.
    state.setTileCharIndex(tile_index, 0, 1, 0x33, false);
    QCOMPARE(state.undoStack()->count(), 2);
}

void TestStateAndCommands::testAddDuplicateAndDeleteTileCommandsUndoRedo()
{
    State state(QString(), QSize(6, 1));
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 }));
    state.setTileCharIndex(0, 0, 0, 10, false);
    state.setTileCharIndex(1, 0, 0, 20, false);
    state.setTileCharIndex(1, 1, 1, 23, false);
    state.setTileCharIndex(2, 0, 0, 30, false);
    state.setTileColorDirect(0, 2U);
    state.setTileColorDirect(1, 5U);
    state.setTileColorDirect(2, 9U);
    QVERIFY(state.replaceMap(QSize(6, 1), State::MapBuffer { 0U, 1U, 2U, 1U, 2U, 0U }));
    state.setTileIndex(1);
    state.clearUndoStack();

    // 1. tileAdd() appends 0-filled tile 3, selects it, leaves map untouched.
    state.tileAdd();
    QCOMPARE(state.maxTiles(), 4);
    QCOMPARE(state.getTileIndex(), 3);
    QCOMPARE(state.getTileCharIndex(3, 0, 0), 0);
    QCOMPARE(state.getTileCharIndex(3, 1, 1), 0);
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 1U, 2U, 1U, 2U, 0U }));

    state.undo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getTileIndex(), 1);

    // 2. tileDuplicate(1) inserts duplicate at index 2, shifts _tileColors and map cells >= 2.
    state.tileDuplicate(1);
    QCOMPARE(state.maxTiles(), 4);
    QCOMPARE(state.getTileIndex(), 2);
    QCOMPARE(state.getTileCharIndex(2, 0, 0), 20);
    QCOMPARE(state.getTileCharIndex(2, 1, 1), 23);
    QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(2U));
    QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(5U));
    QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(5U));
    QCOMPARE(state.tileColors()[3], static_cast<uint8_t>(9U));
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 1U, 3U, 1U, 3U, 0U }));

    state.undo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getTileIndex(), 1);
    QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(9U));
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 1U, 2U, 1U, 2U, 0U }));

    state.redo();
    QCOMPARE(state.maxTiles(), 4);
    QCOMPARE(state.getTileIndex(), 2);
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 1U, 3U, 1U, 3U, 0U }));

    // 3. tileDelete(1): remap cell == 1 -> 0, cell > 1 -> cell - 1, shift _tileColors down.
    state.setTileColorDirect(2, 7U);
    QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 1U, 2U, 3U }));
    state.clearUndoStack();

    state.tileDelete(1);
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 0U, 1U, 2U }));
    QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(2U));
    QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(7U));
    QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(9U));
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 20);
    QCOMPARE(state.getTileCharIndex(2, 0, 0), 30);

    state.undo();
    QCOMPARE(state.maxTiles(), 4);
    QCOMPARE(state.map(), (State::MapBuffer { 0U, 1U, 2U, 3U }));
    QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(5U));
    QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(7U));
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 20);
    QCOMPARE(state.getTileCharIndex(1, 1, 1), 23);

    // 4. Guardrails: 1,024 cap on add/duplicate, 1-tile floor on delete, no-op in Formulaic.
    State max_cap_state;
    QVERIFY(max_cap_state.setTilePropertiesDirect(
        { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
    max_cap_state.clearUndoStack();
    max_cap_state.tileAdd();
    max_cap_state.tileDuplicate(0);
    QCOMPARE(max_cap_state.maxTiles(), State::kMaxArbitraryTiles);
    QCOMPARE(max_cap_state.undoStack()->count(), 0);

    State min_floor_state;
    QVERIFY(min_floor_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
    min_floor_state.clearUndoStack();
    min_floor_state.tileDelete(0);
    QCOMPARE(min_floor_state.maxTiles(), 1);
    QCOMPARE(min_floor_state.undoStack()->count(), 0);

    State formula_state;
    formula_state.tileAdd();
    formula_state.tileDuplicate(0);
    formula_state.tileDelete(0);
    QCOMPARE(formula_state.undoStack()->count(), 0);

    // 5. Signal ordering regression: tilePropertiesUpdated must emit BEFORE tileIndexUpdated
    //    with updated maxTiles() on tileAdd(), tileDuplicate() at end, and DeleteTileCommand::undo().
    {
        State signal_state;
        QVERIFY(signal_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 }));
        signal_state.setTileIndex(2);
        signal_state.clearUndoStack();

        struct SignalTraceEntry {
            QString signal;
            int max_tiles_at_emit = 0;
            int tile_index_arg = -1;
        };
        std::vector<SignalTraceEntry> trace;
        QObject::connect(&signal_state, &State::tilePropertiesUpdated, &signal_state, [&]() {
            trace.push_back({ QStringLiteral("props"), signal_state.maxTiles(), signal_state.getTileIndex() });
        });
        QObject::connect(&signal_state, &State::tileIndexUpdated, &signal_state, [&](int tile_index) {
            trace.push_back({ QStringLiteral("index"), signal_state.maxTiles(), tile_index });
        });

        // 5a. tileAdd() -> 4 tiles, selects index 3
        trace.clear();
        signal_state.tileAdd();
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].max_tiles_at_emit, 4);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].max_tiles_at_emit, 4);
        QCOMPARE(trace[1].tile_index_arg, 3);

        // 5b. tileDuplicate(3) at end -> 5 tiles, selects index 4
        trace.clear();
        signal_state.tileDuplicate(3);
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].max_tiles_at_emit, 5);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].max_tiles_at_emit, 5);
        QCOMPARE(trace[1].tile_index_arg, 4);

        // 5c. tileDelete(4) -> 4 tiles, selects 3; then undo() (DeleteTileCommand::undo()) -> 5 tiles, selects 4
        trace.clear();
        signal_state.tileDelete(4);
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].max_tiles_at_emit, 4);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].max_tiles_at_emit, 4);
        QCOMPARE(trace[1].tile_index_arg, 3);

        trace.clear();
        signal_state.undo();
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].max_tiles_at_emit, 5);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].max_tiles_at_emit, 5);
        QCOMPARE(trace[1].tile_index_arg, 4);
    }
}

void TestStateAndCommands::testDetachSharedTileCharsCommandHiResAndEcm()
{
    // 1. Hi-Res / Multicolor: Tile 0 = {1, 2, 2, 3} where 1 is shared with Tile 1 and 2 repeats internally.
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
        for (int char_index = 0; char_index <= 10; ++char_index) {
            seeded[static_cast<size_t>(char_index) * 8U] = static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(char_index));
        }
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));

        state.setTileCharIndex(0, 0, 0, 1, false);
        state.setTileCharIndex(0, 1, 0, 2, false);
        state.setTileCharIndex(0, 0, 1, 2, false);
        state.setTileCharIndex(0, 1, 1, 3, false);

        state.setTileCharIndex(1, 0, 0, 1, false);
        state.setTileCharIndex(1, 1, 0, 4, false);
        state.setTileCharIndex(1, 0, 1, 5, false);
        state.setTileCharIndex(1, 1, 1, 6, false);

        state.setTileCharIndex(2, 0, 0, 0, false);
        state.setTileCharIndex(2, 1, 0, 7, false);
        state.setTileCharIndex(2, 0, 1, 8, false);
        state.setTileCharIndex(2, 1, 1, 9, false);

        state.setTileCharIndex(3, 0, 0, 10, false);
        state.setTileCharIndex(3, 1, 0, 0, false);
        state.setTileCharIndex(3, 0, 1, 0, false);
        state.setTileCharIndex(3, 1, 1, 0, false);
        state.clearUndoStack();

        QCOMPARE(state.charUsageCount(11), 0);
        QVERIFY(state.hasAliasedSubChars(0));

        const int detached = state.tileDetachSharedChars(0);
        QCOMPARE(detached, 2);
        QCOMPARE(state.undoStack()->count(), 1);
        QVERIFY(!state.hasAliasedSubChars(0));

        // 0x01 -> 11, first 0x02 kept, second 0x02 -> 12, unique 0x03 kept.
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 11);
        QCOMPARE(state.getTileCharIndex(0, 1, 0), 2);
        QCOMPARE(state.getTileCharIndex(0, 0, 1), 12);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), 3);
        QCOMPARE(state.charset()[11U * 8U], static_cast<uint8_t>(0xA1U));
        QCOMPARE(state.charset()[12U * 8U], static_cast<uint8_t>(0xA2U));
        // Tile 1 still references char 1.
        QCOMPARE(state.getTileCharIndex(1, 0, 0), 1);

        // Detaching again when nothing is shared is a 0-return no-op.
        QCOMPARE(state.tileDetachSharedChars(0), 0);
        QCOMPARE(state.undoStack()->count(), 1);

        state.undo();
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 1);
        QCOMPARE(state.getTileCharIndex(0, 1, 0), 2);
        QCOMPARE(state.getTileCharIndex(0, 0, 1), 2);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), 3);
        QCOMPARE(state.charset()[11U * 8U], static_cast<uint8_t>(0U));
        QCOMPARE(state.charset()[12U * 8U], static_cast<uint8_t>(0U));

        state.redo();
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 11);
        QCOMPARE(state.getTileCharIndex(0, 0, 1), 12);
        QCOMPARE(state.charset()[11U * 8U], static_cast<uint8_t>(0xA1U));
    }

    // 2. Graceful truncation when fewer free slots remain than shared cells.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 256 }));
        for (int tile_index = 0; tile_index < 255; ++tile_index) {
            state.setTileCharIndex(tile_index, 0, 0, tile_index, false);
        }
        // Only slot 255 is free; Tile 255 shares char 1 with Tile 1.
        state.setTileCharIndex(255, 0, 0, 1, false);
        QCOMPARE(state.charUsageCount(255), 0);

        State two_cell_state;
        QVERIFY(two_cell_state.setTilePropertiesDirect({ QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 129 }));
        for (int tile_index = 0; tile_index < 127; ++tile_index) {
            two_cell_state.setTileCharIndex(tile_index, 0, 0, tile_index * 2, false);
            two_cell_state.setTileCharIndex(tile_index, 1, 0, tile_index * 2 + 1, false);
        }
        // Used: 0..253. Free: 254, 255 (2 slots). Tile 127 uses {0, 1} (both shared), Tile 128 uses {2, 254}.
        two_cell_state.setTileCharIndex(127, 0, 0, 0, false);
        two_cell_state.setTileCharIndex(127, 1, 0, 1, false);
        two_cell_state.setTileCharIndex(128, 0, 0, 2, false);
        two_cell_state.setTileCharIndex(128, 1, 0, 254, false);
        // Now ONLY slot 255 is free, while Tile 127 has 2 shared cells.
        two_cell_state.clearUndoStack();
        QCOMPARE(two_cell_state.tileDetachSharedChars(127), 1);
        QCOMPARE(two_cell_state.getTileCharIndex(127, 0, 0), 255);
        QCOMPARE(two_cell_state.getTileCharIndex(127, 1, 0), 1);
    }

    // 3. ECM bank bit preservation: {65, 193} both physically slot 1 (banks 1 and 3).
    {
        State state;
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
        seeded[1U * 8U] = 0x5AU;
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 }));

        // Mark physical slot 0 used in Tile 1 so free slot must be in 2..63.
        state.setTileCharIndex(1, 0, 0, 0, false);
        state.setTileCharIndex(1, 1, 0, 0, false);
        state.setTileCharIndex(0, 0, 0, 65, false); // bank 1, phys 1
        state.setTileCharIndex(0, 1, 0, 193, false); // bank 3, phys 1
        state.clearUndoStack();

        const int detached = state.tileDetachSharedChars(0);
        QCOMPARE(detached, 1);
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 65);
        const int new_char = state.getTileCharIndex(0, 1, 0);
        QCOMPARE(new_char & 0xC0, 0xC0); // bank 3 preserved!
        const int free_physical_char = new_char & 0x3F;
        QVERIFY(free_physical_char >= 2 && free_physical_char < 64);
        QCOMPARE(state.charset()[static_cast<size_t>(free_physical_char) * 8U], static_cast<uint8_t>(0x5AU));
        QVERIFY(!state.hasAliasedSubChars(0));

        state.undo();
        QCOMPARE(state.getTileCharIndex(0, 1, 0), 193);
        QCOMPARE(state.charset()[static_cast<size_t>(free_physical_char) * 8U], static_cast<uint8_t>(0U));
    }
}

void TestStateAndCommands::testArbitrarySharedGlyphInvariantsCutClearInvertAndSetCharIndex()
{
    State state;
    state.resetCharsetBuffer();
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    seeded[5U * 8U] = 0xF0U;
    seeded[6U * 8U] = 0x0FU;
    seeded[7U * 8U] = 0xAAU;
    seeded[8U * 8U] = 0x55U;
    state.setCharsetBytes(seeded.data(), seeded.size());
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 50 }));

    // Tile 0: self-aliased {5, 6, 5, 7}.
    state.setTileCharIndex(0, 0, 0, 5, false);
    state.setTileCharIndex(0, 1, 0, 6, false);
    state.setTileCharIndex(0, 0, 1, 5, false);
    state.setTileCharIndex(0, 1, 1, 7, false);

    // Tile 1: non-self-aliased {5, 6, 7, 8} (shares glyphs with Tile 0).
    state.setTileCharIndex(1, 0, 0, 5, false);
    state.setTileCharIndex(1, 1, 0, 6, false);
    state.setTileCharIndex(1, 0, 1, 7, false);
    state.setTileCharIndex(1, 1, 1, 8, false);

    // Tile 2: all-identical {5, 5, 5, 5} for invert deduplication.
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            state.setTileCharIndex(2, x, y, 5, false);
        }
    }

    // Tile 3: holds char 17 for setCharIndex() preservation test.
    state.setTileCharIndex(3, 0, 0, 17, false);
    // Clear tile 5's legacy 1x1 transition seed so only tiles 0..2 reference char 5.
    state.setTileCharIndex(5, 0, 0, 0, false);
    state.clearUndoStack();

    // 1. hasAliasedSubChars() & transform guards.
    QVERIFY(state.hasAliasedSubChars(0));
    QVERIFY(!state.canRotateTile(0));
    state.tileFlipHorizontally(0);
    state.tileFlipVertically(0);
    state.tileRotate(0);
    state.tileShiftLeft(0);
    state.tileShiftRight(0);
    state.tileShiftUp(0);
    state.tileShiftDown(0);
    QCOMPARE(state.undoStack()->count(), 0);

    QVERIFY(!state.hasAliasedSubChars(1));
    QVERIFY(state.canRotateTile(1));
    state.tileFlipHorizontally(1);
    QCOMPARE(state.undoStack()->count(), 1);
    state.undo();
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xF0U));

    // 2. Self-inverse tileInvert() flips glyph 5 once even on {5, 5, 5, 5}.
    state.clearUndoStack();
    state.tileInvert(2);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0x0FU));
    state.undo();
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xF0U));
    state.redo();
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0x0FU));
    state.undo();

    // 3. Non-destructive tileClear() & CutCommand in Arbitrary mode.
    state.clearUndoStack();
    state.tileClear(0);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            QCOMPARE(state.getTileCharIndex(0, x, y), 0);
        }
    }
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xF0U));
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 5);
    state.undo();
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 5);
    QCOMPARE(state.getTileCharIndex(0, 1, 1), 7);

    State::CopyRange tile_cut { };
    tile_cut.type = State::CopyRange::TILES;
    tile_cut.offset = 0;
    tile_cut.blockSize = 1;
    tile_cut.count = 1;
    tile_cut.tileProperties = state.tileProperties();
    state.cut(tile_cut);
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
    QCOMPARE(state.getTileCharIndex(0, 1, 1), 0);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xF0U));
    state.undo();
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 5);
    QCOMPARE(state.getTileCharIndex(0, 1, 1), 7);
    state.redo();
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
    state.undo();

    // 4. setCharIndex() preserves _tileIndex in Arbitrary mode, syncs in Formulaic mode.
    state.setTileIndex(42);
    state.setCharIndex(17);
    QCOMPARE(state.getCharIndex(), 17);
    QCOMPARE(state.getTileIndex(), 42);

    // 5. tilesReferencingChar(), charUsageCount(), exportTileColorsByteCount(), suffix & ActiveDocumentRelay.
    QCOMPARE(state.tilesReferencingChar(5), (std::vector<int> { 0, 1, 2 }));
    QCOMPARE(state.charUsageCount(5), 7); // 2 in tile 0 + 1 in tile 1 + 4 in tile 2
    QCOMPARE(state.exportTileColorsByteCount(), static_cast<size_t>(50));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level.raw"), State::EXPORT_FEATURE_TILES),
        QStringLiteral("level-tiles.raw"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("level-tiles.bin"), State::EXPORT_FEATURE_MAP),
        QStringLiteral("level-map.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("my-tile.raw"), State::EXPORT_FEATURE_TILES),
        QStringLiteral("my-tile-tiles.raw"));

    ActiveDocumentRelay relay;
    State inactive;
    QVERIFY(inactive.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
    relay.setActiveState(&state);
    QSignalSpy spy_relay(&relay, &ActiveDocumentRelay::tileCompositionUpdated);
    inactive.setTileCharIndex(0, 0, 0, 99, false);
    QCOMPARE(spy_relay.count(), 0);
    state.setTileCharIndex(4, 0, 0, 88, false);
    QCOMPARE(spy_relay.count(), 1);
    QCOMPARE(spy_relay.first().at(0).toInt(), 4);

    // 6. copyState() increments _tileTableRevision; reset() clears _tileTable and resets ExportProperties.
    State dest_state;
    dest_state.copyState(state);
    QCOMPARE(dest_state.tileTable(), state.tileTable());
    QVERIFY(dest_state.tileTableRevision() != state.tileTableRevision());

    dest_state.reset();
    QVERIFY(!dest_state.isArbitraryTileLayout());
    QVERIFY(dest_state.tileTable().empty());
    QCOMPARE(dest_state.tileProperties().size, QSize(1, 1));
    QCOMPARE(dest_state.exportProperties().addresses[3], static_cast<uint16_t>(0x4800U));
    QCOMPARE(dest_state.exportProperties().mapWidth, State::MapExportWidth::kAuto);
    QCOMPARE(dest_state.exportTileColorsByteCount(), static_cast<size_t>(State::kLegacyTileColorsCount));

    // Contrast: Formulaic setCharIndex() continues syncing _tileIndex.
    QVERIFY(dest_state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    dest_state.setTileIndex(0);
    dest_state.setCharIndex(12);
    QCOMPARE(dest_state.getTileIndex(), 3);
}

void TestStateAndCommands::testMap16BitOperations256To1023()
{
    State state(QString(), QSize(16, 16));
    QVERIFY(state.setTilePropertiesDirect(
        { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
    QVERIFY(state.replaceMap(QSize(16, 16), State::MapBuffer(256U, 300U)));
    state.clearUndoStack();

    // Build a 1023 wall enclosure around (0..3, 0..3) leaving (1,1) and (2,2) at 300.
    for (int x = 0; x <= 4; ++x) {
        state.mapPaint(QPoint(x, 4), 1023, false);
    }
    for (int y = 0; y <= 4; ++y) {
        state.mapPaint(QPoint(4, y), 1023, false);
    }
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 300);

    // Flood-fill interior (1, 1) from 300 -> 777 without crossing 1023 wall.
    state.mapFill(QPoint(1, 1), 777);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 777);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 3)), 777);
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);
    QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 300);

    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 300);
    state.redo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 777);

    // mapFillRect with 900.
    state.mapFillRect(QRect(6, 6, 3, 3), 900);
    QCOMPARE(state.getTileIndexFromMap(QPoint(6, 6)), 900);
    QCOMPARE(state.getTileIndexFromMap(QPoint(8, 8)), 900);
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(6, 6)), 300);

    // mapClear(500).
    state.mapClear(500);
    for (const uint16_t cell : state.map()) {
        QCOMPARE(cell, static_cast<uint16_t>(500U));
    }
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);

    // setMapSize grow & shrink preserving 16-bit indices > 255.
    state.setMapSize(QSize(20, 20));
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 777);
    QCOMPARE(state.getTileIndexFromMap(QPoint(19, 19)), 0);
    state.setMapSize(QSize(5, 5));
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);
    state.undo();
    QCOMPARE(state.mapSize(), QSize(20, 20));
    state.undo();
    QCOMPARE(state.mapSize(), QSize(16, 16));
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 1023);
}

void TestStateAndCommands::testTileAtlasCache1024TilesAndReverseCharInvalidation()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White

    TileAtlasCache cache;

    // 1. 300 2x2 Arbitrary tiles -> columns() == 32, rows = ceil(300 / 32) = 10 -> 512 x 160 px.
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
    cache.sync(state);
    QCOMPARE(cache.columns(), 32);
    QCOMPARE(cache.atlasImage().size(), QSize(32 * 16, 10 * 16));
    QCOMPARE(cache.lastSyncedTileCount(), 300);

    const QRect rect0_300 = cache.sourceRectForTile(0);
    const QRect rect299_300 = cache.sourceRectForTile(299);
    QVERIFY(cache.atlasImage().rect().contains(rect0_300));
    QVERIFY(cache.atlasImage().rect().contains(rect299_300));
    QVERIFY(!rect0_300.intersects(rect299_300));

    // 2. 1,024 2x2 Arbitrary tiles -> columns() == 32, rows = 32 -> 512 x 512 px.
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
    cache.sync(state);
    QCOMPARE(cache.columns(), 32);
    QCOMPARE(cache.atlasImage().size(), QSize(32 * 16, 32 * 16));
    QCOMPARE(cache.lastSyncedTileCount(), State::kMaxArbitraryTiles);

    const QRect rect0 = cache.sourceRectForTile(0);
    const QRect rect299 = cache.sourceRectForTile(299);
    const QRect rect1023 = cache.sourceRectForTile(1023);
    QVERIFY(cache.atlasImage().rect().contains(rect0));
    QVERIFY(cache.atlasImage().rect().contains(rect299));
    QVERIFY(cache.atlasImage().rect().contains(rect1023));
    QVERIFY(!rect0.intersects(rect299));
    QVERIFY(!rect299.intersects(rect1023));
    QVERIFY(!rect0.intersects(rect1023));

    // 3. Assign char 42 to tiles {3, 150, 299}, leave tile 4 referencing char 10 only.
    for (int tile_index = 0; tile_index < State::kMaxArbitraryTiles; ++tile_index) {
        state.setTileCharIndex(tile_index, 0, 0, 0, false);
        state.setTileCharIndex(tile_index, 1, 0, 0, false);
        state.setTileCharIndex(tile_index, 0, 1, 0, false);
        state.setTileCharIndex(tile_index, 1, 1, 0, false);
    }
    state.setTileCharIndex(3, 0, 0, 42, false);
    state.setTileCharIndex(150, 0, 0, 42, false);
    state.setTileCharIndex(299, 0, 0, 42, false);
    state.setTileCharIndex(4, 0, 0, 10, false);

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    cache.sync(state);
    const QImage& layer2 = cache.atlasImageForColor(state, 2); // Red
    QCOMPARE(layer2.pixelColor(cache.sourceRectForTile(3).topLeft()), Palette::getColor(0));

    // Paint pixel (0, 0) of char 42 via tile 3 and mark ONLY char 42 dirty.
    state.tilePaint(3, QPoint(0, 0), State::PEN_FOREGROUND, false);
    cache.markTilesDirtyForChars(42, 1, state);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 3);

    for (const int tile_index : { 3, 150, 299 }) {
        const QRect tile_rect = cache.sourceRectForTile(tile_index);
        QCOMPARE(cache.atlasImage().pixelColor(tile_rect.topLeft()), Palette::getColor(1));
        QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(tile_rect.topLeft()), Palette::getColor(2));
    }
    const QRect tile4_rect = cache.sourceRectForTile(4);
    QCOMPARE(cache.atlasImage().pixelColor(tile4_rect.topLeft()), Palette::getColor(0));
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(tile4_rect.topLeft()), Palette::getColor(0));

    // 4. Stale _cachedTileTableRevision check: add char 42 to tile 7 without calling sync() first,
    //    then call markTilesDirtyForChars(42, 1, state) -> must rebuild _charToTiles and include tile 7.
    state.setTileCharIndex(7, 0, 0, 42, false);
    state.tilePaint(7, QPoint(1, 0), State::PEN_FOREGROUND, false);
    cache.markTilesDirtyForChars(42, 1, state);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 4);
    QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(7).topLeft() + QPoint(1, 0)), Palette::getColor(1));
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(7).topLeft() + QPoint(1, 0)), Palette::getColor(2));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testBitmapModePredicatesCapacityAndColorPlanes()
{
    State state;

    // 1. Default factory helpers & lazy-empty _screenColorMaps in Text/ECM.
    QCOMPARE(State::makeDefaultCharsetBuffer().size(), static_cast<size_t>(256 * 8));
    QCOMPARE(State::makeDefaultCharsetBuffer(1000).size(), static_cast<size_t>(1000 * 8));
    QCOMPARE(State::makeDefaultTileColorsBuffer().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(State::makeDefaultTileScreenColorsBuffer().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(State::makeDefaultTileScreenColorsBuffer(2000).size(), static_cast<size_t>(2000));
    QCOMPARE(State::makeDefaultTileScreenColorsBuffer()[0], State::kDefaultScreenColor);
    QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(1U));
    QVERIFY(!state.hasAnyScreenColorMap());
    QCOMPARE(state.screenColorMapAt(0), nullptr);

    // 2. All 5 CharacterMode predicates, capacities, and shouldBeDisplayedInMulticolor2.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    QVERIFY(!state.isBitmapMode());
    QVERIFY(!state.isBitmapHiResMode());
    QVERIFY(!state.isBitmapMulticolorMode());
    QVERIFY(!state.isMulticolorMode());
    QVERIFY(!state.isAnyMulticolorMode());
    QCOMPARE(state.maxChars(), 256);
    QCOMPARE(state.activeCharCount(), 256);
    QCOMPARE(state.maxAllowedTiles(), State::kMaxArbitraryTiles);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 3U);
    QVERIFY(state.isMulticolorMode());
    QVERIFY(state.isAnyMulticolorMode());
    QVERIFY(!state.isBitmapMode());
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.setPenColorDirect(State::PEN_FOREGROUND, 11U);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));

    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.isExtendedColorMode());
    QVERIFY(!state.isBitmapMode());
    QVERIFY(!state.isMulticolorMode());
    QVERIFY(!state.isAnyMulticolorMode());
    QCOMPARE(state.maxChars(), 256);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
    QVERIFY(state.isBitmapMode());
    QVERIFY(state.isBitmapHiResMode());
    QVERIFY(!state.isBitmapMulticolorMode());
    QVERIFY(!state.isMulticolorMode());
    QVERIFY(!state.isAnyMulticolorMode());
    QCOMPARE(state.maxChars(), State::kMaxBitmapChars);
    QCOMPARE(state.maxAllowedTiles(), State::kMaxBitmapTiles);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 2U); // bit 3 cleared -> STILL 2bpp in Bitmap MC!
    QVERIFY(state.isBitmapMode());
    QVERIFY(!state.isBitmapHiResMode());
    QVERIFY(state.isBitmapMulticolorMode());
    QVERIFY(!state.isMulticolorMode());
    QVERIFY(state.isAnyMulticolorMode());
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));

    // 3. Atomic assignImportedBuffers(..., targetMode, ...) validates before mutating.
    State::CharsetBuffer bitmap_charset = State::makeDefaultCharsetBuffer(1000);
    bitmap_charset[999U * 8U] = 0xA5U;
    State::TileColorsBuffer bitmap_colors = State::makeDefaultTileColorsBuffer(1500);
    bitmap_colors[1200] = 0x0EU;
    State::TileScreenColorsBuffer bitmap_screen_colors = State::makeDefaultTileScreenColorsBuffer(1500);
    bitmap_screen_colors[1200] = 0x72U;
    State::TileProperties bitmap_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1500 };
    std::vector<uint16_t> bitmap_table(1500U, uint16_t { 0U });
    bitmap_table[1200] = 999U;
    State::MapBuffer bitmap_map(40U * 25U, uint16_t { 1200U });
    State::ScreenColorMapBuffer bitmap_screen_map(40U * 25U, uint8_t { 0x3AU });

    // Reject 1000-char charset for Text mode without mutating existing state.
    State atomic_state;
    QVERIFY(!atomic_state.assignImportedBuffers(
        bitmap_charset,
        bitmap_colors,
        QSize(40, 25),
        { bitmap_map },
        { },
        bitmap_properties,
        bitmap_table,
        State::CHARACTER_MODE_HIRES,
        bitmap_screen_colors,
        { bitmap_screen_map }));
    QCOMPARE(atomic_state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(atomic_state.activeCharCount(), 256);
    QVERIFY(!atomic_state.hasAnyScreenColorMap());
    QCOMPARE(atomic_state.screenColorMapAt(0), nullptr);

    // Reject out-of-range tileTable char index (>= 1000) without mutating.
    std::vector<uint16_t> bad_table = bitmap_table;
    bad_table[10] = 1000U;
    QVERIFY(!atomic_state.assignImportedBuffers(
        bitmap_charset,
        bitmap_colors,
        QSize(40, 25),
        { bitmap_map },
        { },
        bitmap_properties,
        bad_table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bitmap_screen_colors,
        { bitmap_screen_map }));
    QCOMPARE(atomic_state.characterMode(), State::CHARACTER_MODE_HIRES);

    // Valid Bitmap commit succeeds atomically.
    QVERIFY(atomic_state.assignImportedBuffers(
        bitmap_charset,
        bitmap_colors,
        QSize(40, 25),
        { bitmap_map },
        { },
        bitmap_properties,
        bitmap_table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bitmap_screen_colors,
        { bitmap_screen_map }));
    QCOMPARE(atomic_state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(atomic_state.activeCharCount(), 1000);
    QCOMPARE(atomic_state.maxTiles(), 1500);
    QCOMPARE(atomic_state.getTileCharIndex(1200, 0, 0), 999);
    QCOMPARE(atomic_state.charset()[999U * 8U], uint8_t { 0xA5U });
    QCOMPARE(atomic_state.getScreenColorForTile(1200), uint8_t { 0x72U });
    QCOMPARE(atomic_state.getScreenColorFromMap(0, QPoint(5, 5)), static_cast<int>(0x3AU));

    // ExportProperties 5th address & feature masks.
    QCOMPARE(atomic_state.exportProperties().addresses[4], uint16_t { 0x4C00U });
    QCOMPARE(static_cast<int>(State::EXPORT_FEATURE_V5_VALID_MASK), 0x7F);
    QCOMPARE(static_cast<int>(State::EXPORT_FEATURE_V6_VALID_MASK), 0xFF);
    QVERIFY((State::EXPORT_FEATURE_SELECTABLE_MASK & State::EXPORT_FEATURE_SCREEN_COLORS) != 0);
}

void TestStateAndCommands::testBitmapPenColorsAndScreenColorMapMutations()
{
    State state(QString(), QSize(6, 4));
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);

    // 1. Per-tile getColorForPen / setColorForPen for VmxHi, VmxLo, and full 4-bit CmxLo.
    state.setColorForPen(State::PEN_MULTICOLOR1, 0x0DU, 3);
    state.setColorForPen(State::PEN_MULTICOLOR2, 0x04U, 3);
    state.setColorForPen(State::PEN_FOREGROUND, 0x0FU, 3); // full 4-bit 15 (no & 7 mask!)
    QCOMPARE(state.getColorForPen(State::PEN_MULTICOLOR1, 3), 0x0D);
    QCOMPARE(state.getColorForPen(State::PEN_MULTICOLOR2, 3), 0x04);
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 3), 0x0F);
    QCOMPARE(state.getScreenColorForTile(3), uint8_t { 0xD4U });

    state.undo();
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 3), static_cast<int>(State::TILE_COLORS_DEFAULT));
    state.redo();
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 3), 0x0F);

    // 2. PER_CHAR screenColorMapPaint + PaintMapCommand + FillMapRectCommand + CutCommand + PasteCommand.
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 0x0AU);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 0x02U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 0x0CU);

    state.screenColorMapPaint(QPoint(1, 1), uint8_t { 0x95U });
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x95);
    state.undo();
    QVERIFY(state.getScreenColorFromMap(QPoint(1, 1)) != 0x95);
    state.redo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x95);

    state.mapPaint(QPoint(2, 1), 7, false);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 7);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 0x0C);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xA2);
    state.undo();
    QVERIFY(state.getScreenColorFromMap(QPoint(2, 1)) != 0xA2);
    state.redo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xA2);

    state.setPenColorDirect(State::PEN_MULTICOLOR1, 0x06U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 0x0EU);
    state.mapFillRect(QRect(0, 0, 2, 2), 9);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), 0x6E);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x6E);
    state.undo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x95);
    state.redo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x6E);

    // Cut resets screen color to kDefaultScreenColor; undo restores 0x6E.
    State::CopyRange map_range { };
    map_range.type = State::CopyRange::MAP;
    map_range.offset = 0;
    map_range.blockSize = 2;
    map_range.skip = 4;
    map_range.count = 2;
    const ClipboardPayload copied = ClipboardCodec::fromStateSelection(state, map_range);
    QCOMPARE(copied.mapScreenColors.size(), static_cast<size_t>(4));
    QCOMPARE(copied.mapScreenColors[0], uint8_t { 0x6EU });

    state.cut(map_range);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), static_cast<int>(State::kDefaultScreenColor));
    state.undo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), 0x6E);

    // Paste copies screen colors into destination cells and undoes cleanly.
    state.paste(3, copied);
    QCOMPARE(state.getScreenColorFromMap(QPoint(3, 0)), 0x6E);
    QCOMPARE(state.getScreenColorFromMap(QPoint(4, 1)), 0x6E);
    state.undo();
    QVERIFY(state.getScreenColorFromMap(QPoint(3, 0)) != 0x6E);

    // 3. Multi-map AddMap / Duplicate / Delete / SetMapSize keep _screenColorMaps synchronized.
    state.mapDuplicate();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(static_cast<int>(state.screenColorMaps().size()), 2);
    QCOMPARE(state.getScreenColorFromMap(1, QPoint(0, 0)), 0x6E);

    state.setMapSize(QSize(3, 2));
    QCOMPARE(state.screenColorMapAt(1)->size(), static_cast<size_t>(6));
    state.undo();
    QCOMPARE(state.screenColorMapAt(1)->size(), static_cast<size_t>(24));
    QCOMPARE(state.getScreenColorFromMap(1, QPoint(0, 0)), 0x6E);

    state.mapDelete();
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(static_cast<int>(state.screenColorMaps().size()), 1);
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(static_cast<int>(state.screenColorMaps().size()), 2);
    QCOMPARE(state.getScreenColorFromMap(1, QPoint(0, 0)), 0x6E);
}

void TestStateAndCommands::testBitmapModeSwitchAnd16BitTileCommandsUndoRedo()
{
    // 1. Text -> Bitmap -> Undo restores empty _screenColorMaps plane and Hi-Res mode.
    {
        State state(QString(), QSize(4, 4));
        QVERIFY(!state.hasAnyScreenColorMap());
        QCOMPARE(state.screenColorMapAt(0), nullptr);
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(1));
        QVERIFY(state.screenColorMapAt(0) != nullptr);
        state.undo();
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QVERIFY(!state.hasAnyScreenColorMap());
        QCOMPARE(state.screenColorMapAt(0), nullptr);
    }

    // 2. Bitmap (1000 chars, 16-bit _tileTable) -> Text -> Undo -> Redo is 100% lossless!
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1000);
    charset[700U * 8U] = 0xAAU;
    charset[999U * 8U] = 0x55U;
    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer(400);
    colors[350] = 0x0DU;
    State::TileScreenColorsBuffer screen_colors = State::makeDefaultTileScreenColorsBuffer(400);
    screen_colors[350] = 0xB3U;
    State::TileProperties tile_properties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 400 };
    std::vector<uint16_t> table(400U * 2U, uint16_t { 0U });
    table[350U * 2U + 0U] = 700U;
    table[350U * 2U + 1U] = 999U;
    State::MapBuffer map(4U * 4U, uint16_t { 350U });
    State::ScreenColorMapBuffer screen_map(4U * 4U, uint8_t { 0x4CU });

    QVERIFY(state.assignImportedBuffers(
        charset,
        colors,
        QSize(4, 4),
        { map },
        { },
        tile_properties,
        table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        screen_colors,
        { screen_map }));

    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.activeCharCount(), 256);
    QVERIFY(!state.hasAnyScreenColorMap());
    QCOMPARE(state.screenColorMapAt(0), nullptr);

    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.activeCharCount(), 1000);
    QCOMPARE(state.charset()[999U * 8U], uint8_t { 0x55U });
    QCOMPARE(state.getTileCharIndex(350, 0, 0), 700);
    QCOMPARE(state.getTileCharIndex(350, 1, 0), 999);
    QCOMPARE(state.getScreenColorForTile(350), uint8_t { 0xB3U });
    QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x4C);

    state.redo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);

    // 3. 16-bit tile commands on char indices >= 256: SetTileChar, hasAliasedSubChars,
    //    PaintTile, DetachSharedTileChars, AddTile/Duplicate, DeleteTile, ClearTile.
    state.setTileCharIndex(10, 0, 0, 700, false);
    state.setTileCharIndex(10, 1, 0, 700, false);
    QCOMPARE(state.getTileCharIndex(10, 0, 0), 700);
    QVERIFY(state.hasAliasedSubChars(10));

    state.tilePaint(350, QPoint(0, 0), State::PEN_FOREGROUND, false);
    QCOMPARE(state.tileGetPen(350, QPoint(0, 0)), State::PEN_FOREGROUND);
    state.undo();
    QCOMPARE(state.charset()[700U * 8U], uint8_t { 0xAAU });

    const int detached = state.tileDetachSharedChars(10);
    QVERIFY(detached >= 1);
    QVERIFY(!state.hasAliasedSubChars(10));
    state.undo();
    QVERIFY(state.hasAliasedSubChars(10));

    state.tileDuplicate(350);
    QCOMPARE(state.maxTiles(), 401);
    QCOMPARE(state.getTileCharIndex(351, 0, 0), 700);
    QCOMPARE(state.getTileCharIndex(351, 1, 0), 999);
    QCOMPARE(state.getScreenColorForTile(351), uint8_t { 0xB3U });
    state.undo();
    QCOMPARE(state.maxTiles(), 400);

    state.tileDelete(350);
    QCOMPARE(state.maxTiles(), 399);
    state.undo();
    QCOMPARE(state.maxTiles(), 400);
    QCOMPARE(state.getTileCharIndex(350, 1, 0), 999);
    QCOMPARE(state.getScreenColorForTile(350), uint8_t { 0xB3U });

    state.tileClear(350);
    QCOMPARE(state.getTileCharIndex(350, 0, 0), 0);
    state.undo();
    QCOMPARE(state.getTileCharIndex(350, 0, 0), 700);
    QCOMPARE(state.getTileCharIndex(350, 1, 0), 999);

    // 4. CHARS copy/paste/cut + undo/redo at offset >= 256 in Bitmap mode (preserving tileScreenColors).
    state.setTileScreenColorDirect(700, uint8_t { 0xE5U });
    State::CopyRange chars_range { };
    chars_range.type = State::CopyRange::CHARS;
    chars_range.offset = 700;
    chars_range.blockSize = 1;
    chars_range.skip = 0;
    chars_range.count = 1;
    const ClipboardPayload copied_char = ClipboardCodec::fromStateSelection(state, chars_range);
    state.paste(800, copied_char);
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });
    QCOMPARE(state.getScreenColorForTile(800), uint8_t { 0xE5U });
    state.undo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0x00U });
    state.redo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });
    QCOMPARE(state.getScreenColorForTile(800), uint8_t { 0xE5U });

    State::CopyRange cut_char_range = chars_range;
    cut_char_range.offset = 800;
    state.cut(cut_char_range);
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0x00U });
    state.undo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });

    // 5. setCharacterMode(CHARACTER_MODE_HIRES) from Bitmap mode -> undo() restores full 1000-char Bitmap state losslessly.
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.activeCharCount(), 256);
    QVERIFY(!state.hasAnyScreenColorMap());
    QCOMPARE(state.screenColorMapAt(0), nullptr);
    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.activeCharCount(), 1000);
    QCOMPARE(state.charset()[999U * 8U], uint8_t { 0x55U });
    QCOMPARE(state.getTileCharIndex(350, 1, 0), 999);
    QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x4C);

    // 6. assignImportedBuffers with Text targetMode defaults empty _screenColorMaps to empty sparse planes,
    //    while preserving caller-supplied sparse planes for multi-bank Bank-0-Text + Bank-1-Bitmap imports.
    {
        State text_state;
        State::CharsetBuffer text_charset = State::makeDefaultCharsetBuffer(256);
        State::TileColorsBuffer text_colors = State::makeDefaultTileColorsBuffer();
        State::MapBuffer text_map(4U * 4U, uint16_t { 0U });
        QVERIFY(text_state.assignImportedBuffers(
            text_charset,
            text_colors,
            QSize(4, 4),
            { text_map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_HIRES));
        QVERIFY(!text_state.hasAnyScreenColorMap());
        QCOMPARE(text_state.screenColorMapAt(0), nullptr);

        State::ScreenColorMapBuffer bitmap_map_plane(4U * 4U, uint8_t { 0xABU });
        QVERIFY(text_state.assignImportedBuffers(
            text_charset,
            text_colors,
            QSize(4, 4),
            { text_map, text_map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_HIRES,
            { },
            { State::ScreenColorMapBuffer { }, bitmap_map_plane }));
        QVERIFY(text_state.hasAnyScreenColorMap());
        QCOMPARE(text_state.screenColorMapAt(0), nullptr);
        QVERIFY(text_state.screenColorMapAt(1) != nullptr);
        QCOMPARE(text_state.screenColorMapAt(1)->at(0), uint8_t { 0xABU });
    }

    // 7. Growing >1024 Arbitrary tiles after setCharacterModeDirect(BITMAP_MULTICOLOR) safely resizes color buffers.
    {
        State direct_bitmap_state;
        direct_bitmap_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QVERIFY(direct_bitmap_state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1500 }));
        QCOMPARE(direct_bitmap_state.maxTiles(), 1500);
        direct_bitmap_state.tileDuplicate(1499);
        QCOMPARE(direct_bitmap_state.maxTiles(), 1501);
        direct_bitmap_state.tileDelete(1500);
        QCOMPARE(direct_bitmap_state.maxTiles(), 1500);
    }
}

void TestStateAndCommands::testDocumentImageRendererAndTileAtlasCacheBitmapModes()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(0);

    // 1. Bitmap Hi-Res: 300 chars (10 charset rows -> 256x80), GLOBAL / PER_TILE / PER_CHAR + transparent bg.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(300);
        // Char 299: row 0 = 0xAA (10101010 -> bit7=1 VmxHi, bit6=0 VmxLo).
        charset[299U * 8U + 0U] = 0xAAU;
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(300);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(300);
        tile_screen_colors[299] = 0x72U; // VmxHi = 7 (Yellow), VmxLo = 2 (Red)
        State::MapBuffer map(2U, uint16_t { 299U });
        State::ScreenColorMapBuffer screen_map = { 0xE6U, 0x3AU }; // cell0: 14/6, cell1: 3/10

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(2, 1),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            tile_screen_colors,
            { screen_map }));
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 1U); // Global VmxHi = 1
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 0U); // Global VmxLo = 0

        // GLOBAL mode: renderCharset dynamic rows = ceil(300/32) = 10 -> 256x80.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        const QImage charset_image = DocumentImageRenderer::renderCharset(state, false);
        QCOMPARE(charset_image.size(), QSize(256, 80));
        // Char 299 is at col = 299 % 32 = 11, row = 299 / 32 = 9.
        QCOMPARE(charset_image.pixelColor(11 * 8 + 0, 9 * 8 + 0), Palette::getColor(1));
        QCOMPARE(charset_image.pixelColor(11 * 8 + 1, 9 * 8 + 0), Palette::getColor(0));

        // PER_TILE mode: renderTileset uses tile_screen_colors[299] = 0x72.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        const QImage tileset_image = DocumentImageRenderer::renderTileset(state, false);
        QCOMPARE(tileset_image.pixelColor(11 * 8 + 0, 9 * 8 + 0), Palette::getColor(7));
        QCOMPARE(tileset_image.pixelColor(11 * 8 + 1, 9 * 8 + 0), Palette::getColor(2));

        // PER_CHAR mode: renderMap uses screenColorMaps per cell; transparentBackground clears bit 0.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        const QImage map_image = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(map_image.size(), QSize(16, 8));
        QCOMPARE(map_image.pixelColor(0, 0), Palette::getColor(14));
        QCOMPARE(map_image.pixelColor(1, 0), Palette::getColor(6));
        QCOMPARE(map_image.pixelColor(8, 0), Palette::getColor(3));
        QCOMPARE(map_image.pixelColor(9, 0), Palette::getColor(10));

        const QImage map_transparent = DocumentImageRenderer::renderMap(state, true);
        QCOMPARE(map_transparent.pixelColor(0, 0), Palette::getColor(14));
        QCOMPARE(map_transparent.pixelColor(1, 0).alpha(), 0);

        // Direct drawTileToImage helper with forcedScreenColor.
        QImage direct(8, 8, QImage::Format_ARGB32);
        direct.fill(0U);
        DocumentImageRenderer::drawTileToImage(state, direct, 0, 0, 299, 1, 1, false, -1, 0x5BU);
        QCOMPARE(direct.pixelColor(0, 0), Palette::getColor(5));
        QCOMPARE(direct.pixelColor(1, 0), Palette::getColor(11));
    }

    // 2. Bitmap Multicolor: full 4-bit CmxLo (0..15, no & 7 mask), TileAtlasCache >1024 tiles (64 cols),
    //    reverse index for char >= 256, and zero _colorLayers allocation.
    {
        State state;
        constexpr int kTileCount = 1200;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(kTileCount);
        // Char 1199: row 0 = 0x1B = 00 01 10 11 -> $D021, VmxHi, VmxLo, CmxLo.
        charset[1199U * 8U + 0U] = 0x1BU;
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(kTileCount);
        tile_colors[1199] = 14U; // Light Blue (> 7, MUST NOT be masked to 6!)
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(kTileCount);
        tile_screen_colors[1199] = 0x5CU; // VmxHi = 5, VmxLo = 12
        std::vector<uint16_t> tile_table(static_cast<size_t>(kTileCount), uint16_t { 0U });
        for (int i = 0; i < kTileCount; ++i) {
            tile_table[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        State::MapBuffer map = { 1199U };
        State::ColorMapBuffer color_map = { 13U }; // Light Green (> 7!)
        State::ScreenColorMapBuffer screen_map = { 0x89U }; // VmxHi = 8, VmxLo = 9

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(1, 1),
            { map },
            { color_map },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, kTileCount },
            tile_table,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            tile_screen_colors,
            { screen_map }));
        state.setPenColorDirect(State::PEN_BACKGROUND, 2U); // $D021 = Red
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        // DocumentImageRenderer PER_TILE check (full 4-bit CmxLo = 14).
        const QImage map_per_tile = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(map_per_tile.pixelColor(0, 0), Palette::getColor(2)); // 00 -> $D021
        QCOMPARE(map_per_tile.pixelColor(2, 0), Palette::getColor(5)); // 01 -> VmxHi
        QCOMPARE(map_per_tile.pixelColor(4, 0), Palette::getColor(12)); // 10 -> VmxLo
        QCOMPARE(map_per_tile.pixelColor(6, 0), Palette::getColor(14)); // 11 -> CmxLo (14, not 6!)

        // TileAtlasCache: 1200 tiles -> 64 columns, pixel parity, reverse index for char 1199.
        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.columns(), 64);
        QCOMPARE(cache.lastSyncedTileCount(), kTileCount);
        const QRect rect1199 = cache.sourceRectForTile(1199);
        QCOMPARE(rect1199, QRect((1199 % 64) * 8, (1199 / 64) * 8, 8, 8));
        QCOMPARE(cache.atlasImage().pixelColor(rect1199.x() + 0, rect1199.y()), Palette::getColor(2));
        QCOMPARE(cache.atlasImage().pixelColor(rect1199.x() + 2, rect1199.y()), Palette::getColor(5));
        QCOMPARE(cache.atlasImage().pixelColor(rect1199.x() + 4, rect1199.y()), Palette::getColor(12));
        QCOMPARE(cache.atlasImage().pixelColor(rect1199.x() + 6, rect1199.y()), Palette::getColor(14));

        // Partial invalidation via reverse index for char >= 256.
        cache.markTilesDirtyForChars(1199, 1, state);
        QVERIFY(cache.isTileDirty(1199));
        QVERIFY(!cache.isTileDirty(0));
        cache.sync(state);
        QCOMPARE(cache.lastSyncedTileCount(), 1);

        // PER_CHAR mode: DocumentImageRenderer uses full 4-bit colorMap (13) + screenMap (0x89),
        // and TileAtlasCache never allocates _colorLayers in Bitmap modes.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        const QImage map_per_char = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(map_per_char.pixelColor(0, 0), Palette::getColor(2));
        QCOMPARE(map_per_char.pixelColor(2, 0), Palette::getColor(8));
        QCOMPARE(map_per_char.pixelColor(4, 0), Palette::getColor(9));
        QCOMPARE(map_per_char.pixelColor(6, 0), Palette::getColor(13));

        const QImage& fallback_atlas = cache.atlasImageForColor(state, 13);
        QCOMPARE(fallback_atlas.size(), cache.atlasImage().size());
        for (int color_index = 0; color_index < 16; ++color_index) {
            QVERIFY(!cache.isColorLayerInitialized(color_index));
        }
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testSmallBitmapToTextAndEcmNormalizesBuffersAndUndoRestoresLosslessly()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    constexpr int kSmallCharCount = 52;
    State::CharsetBuffer small_charset(static_cast<size_t>(kSmallCharCount * 8), uint8_t { 0U });
    for (size_t i = 0U; i < small_charset.size(); ++i) {
        small_charset[i] = static_cast<uint8_t>((i * 29U + 7U) & 0xFFU);
    }
    State::TileColorsBuffer small_tile_colors(static_cast<size_t>(kSmallCharCount), uint8_t { 5U });
    small_tile_colors[0] = 3U;
    small_tile_colors[51] = 14U;
    State::TileScreenColorsBuffer small_screen_colors(static_cast<size_t>(kSmallCharCount), uint8_t { 0x62U });
    small_screen_colors[0] = 0xE6U;
    small_screen_colors[51] = 0x10U;
    const State::MapBuffer map(40U * 25U, uint16_t { 0U });

    State state;
    QVERIFY(state.assignImportedBuffers(
        small_charset,
        small_tile_colors,
        QSize(40, 25),
        { map },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_BITMAP_HIRES,
        small_screen_colors,
        { }));
    state.clearUndoStack();

    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset().size(), static_cast<size_t>(kSmallCharCount * 8));
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxBitmapTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxBitmapTiles));

    const State::CharsetBuffer original_charset = state.charset();
    const State::TileColorsBuffer original_tile_colors = state.tileColors();
    const State::TileScreenColorsBuffer original_tile_screen_colors = state.tileScreenColors();
    const std::vector<State::ScreenColorMapBuffer> original_screen_color_maps = state.screenColorMaps();

    // 1. Switch 52-char Bitmap Hi-Res -> Text Hi-Res: buffers must normalize to 2048 B / 1024 entries.
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(std::memcmp(state.charset().data(), original_charset.data(), original_charset.size()), 0);
    for (size_t i = original_charset.size(); i < state.charset().size(); ++i) {
        QCOMPARE(state.charset()[i], uint8_t { 0U });
    }
    QCOMPARE(state.tileColors()[0], uint8_t { 3U });
    QCOMPARE(state.tileColors()[51], uint8_t { 14U });
    QCOMPARE(state.tileColors()[52], State::TILE_COLORS_DEFAULT);
    QCOMPARE(state.tileColors()[State::kMaxArbitraryTiles - 1], State::TILE_COLORS_DEFAULT);
    QCOMPARE(state.tileScreenColors()[0], uint8_t { 0xE6U });
    QCOMPARE(state.tileScreenColors()[52], State::kDefaultScreenColor);
    QCOMPARE(state.tileScreenColors()[State::kMaxArbitraryTiles - 1], State::kDefaultScreenColor);

    // Save v5 project and reload into a fresh State.
    const QString hires_path = temp_dir.filePath(QStringLiteral("small_bitmap_to_hires.vchar64proj"));
    const vchar64::Result<void> save_hires = state.saveProject(hires_path);
    QVERIFY2(save_hires.isOk(), save_hires.isOk() ? "" : qPrintable(save_hires.error().detail));

    State reloaded_hires;
    const vchar64::Result<vchar64::ImportReport> load_hires = reloaded_hires.openFile(hires_path);
    QVERIFY2(load_hires.isOk(), load_hires.isOk() ? "" : qPrintable(load_hires.error().detail));
    QCOMPARE(reloaded_hires.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(reloaded_hires.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(reloaded_hires.charset(), state.charset());

    // Undo must restore the exact 52-char Bitmap buffer losslessly.
    state.undo();
    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset(), original_charset);
    QCOMPARE(state.tileColors(), original_tile_colors);
    QCOMPARE(state.tileScreenColors(), original_tile_screen_colors);
    QCOMPARE(state.screenColorMaps(), original_screen_color_maps);

    // 2. Switch 52-char Bitmap Hi-Res -> ECM: buffers must normalize to 2048 B (>= 512 B ECM export).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE));
    QVERIFY(state.exportCharsetByteCount() <= state.charset().size());
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));

    const QString ecm_path = temp_dir.filePath(QStringLiteral("small_bitmap_to_ecm.vchar64proj"));
    const vchar64::Result<void> save_ecm = state.saveProject(ecm_path);
    QVERIFY2(save_ecm.isOk(), save_ecm.isOk() ? "" : qPrintable(save_ecm.error().detail));

    State reloaded_ecm;
    const vchar64::Result<vchar64::ImportReport> load_ecm = reloaded_ecm.openFile(ecm_path);
    QVERIFY2(load_ecm.isOk(), load_ecm.isOk() ? "" : qPrintable(load_ecm.error().detail));
    QCOMPARE(reloaded_ecm.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(reloaded_ecm.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));

    // Undo again restores the exact 52-char Bitmap buffer losslessly.
    state.undo();
    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset(), original_charset);
    QCOMPARE(state.tileColors(), original_tile_colors);
    QCOMPARE(state.tileScreenColors(), original_tile_screen_colors);
    QCOMPARE(state.screenColorMaps(), original_screen_color_maps);
}

void TestStateAndCommands::testInterleavedMaxCeiling255EnforcementAndRoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    QCOMPARE(State::kMaxInterleaved, 255);

    // 1. Text Hi-Res: interleaved == 256 must be rejected; interleaved == 255 must round-trip via v5.
    {
        State text_state;
        QVERIFY(!text_state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 256, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(text_state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 255, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(text_state.tileProperties().interleaved, 255);

        const QString text_path = temp_dir.filePath(QStringLiteral("interleaved_255_text.vchar64proj"));
        const vchar64::Result<void> save_result = text_state.saveProject(text_path);
        QVERIFY2(save_result.isOk(), save_result.isOk() ? "" : qPrintable(save_result.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = reloaded.openFile(text_path);
        QVERIFY2(load_result.isOk(), load_result.isOk() ? "" : qPrintable(load_result.error().detail));
        QCOMPARE(reloaded.tileProperties().interleaved, 255);
    }

    // 2. Bitmap Hi-Res (1,000 chars): interleaved == 256 and 500 must be rejected; 255 must round-trip via v6.
    {
        State bitmap_state;
        constexpr int kCharCount = 1000;
        const State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(kCharCount);
        const State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(kCharCount);
        const State::TileScreenColorsBuffer screen_colors = State::makeDefaultTileScreenColorsBuffer(kCharCount);
        const State::MapBuffer map(40U * 25U, uint16_t { 0U });
        QVERIFY(bitmap_state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(40, 25),
            { map },
            { },
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            screen_colors,
            { }));

        QVERIFY(!bitmap_state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 256, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!bitmap_state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 500, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(bitmap_state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 255, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(bitmap_state.tileProperties().interleaved, 255);

        const QString bitmap_path = temp_dir.filePath(QStringLiteral("interleaved_255_bitmap.vchar64proj"));
        const vchar64::Result<void> save_result = bitmap_state.saveProject(bitmap_path);
        QVERIFY2(save_result.isOk(), save_result.isOk() ? "" : qPrintable(save_result.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = reloaded.openFile(bitmap_path);
        QVERIFY2(load_result.isOk(), load_result.isOk() ? "" : qPrintable(load_result.error().detail));
        QVERIFY(reloaded.isBitmapHiResMode());
        QCOMPARE(reloaded.tileProperties().size, QSize(2, 1));
        QCOMPARE(reloaded.tileProperties().interleaved, 255);
    }
}

void TestStateAndCommands::testScreenColorMapPaintMaskedNibblesSingleCommandUndoRedo()
{
    State state;
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setMapSize(QSize(4, 4));
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);

    // Seed a 2x2 interior rectangle with distinct VmxHi/VmxLo nibbles.
    state.screenColorMapPaint(QPoint(1, 1), uint8_t { 0x12U });
    state.screenColorMapPaint(QPoint(2, 1), uint8_t { 0x34U });
    state.screenColorMapPaint(QPoint(1, 2), uint8_t { 0x56U });
    state.screenColorMapPaint(QPoint(2, 2), uint8_t { 0x78U });
    const int outside_before = state.getScreenColorFromMap(QPoint(0, 0));
    state.clearUndoStack();

    QSignalSpy map_spy(&state, &State::mapContentUpdated);

    // Paint VmxHi (0xF0U mask) over the 2x2 rect in a single command.
    const QRect rect(1, 1, 2, 2);
    state.screenColorMapPaint(rect, uint8_t { 0xA0U }, uint8_t { 0xF0U });
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(map_spy.count(), 1);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xA2);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xA4);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xA6);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xA8);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), outside_before);

    // Paint VmxLo (0x0FU mask) over the same 2x2 rect in a single command.
    state.screenColorMapPaint(rect, uint8_t { 0x0BU }, uint8_t { 0x0FU });
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(map_spy.count(), 2);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), outside_before);

    // No-op masked paints (already matching or zero mask) push nothing.
    state.screenColorMapPaint(rect, uint8_t { 0x0BU }, uint8_t { 0x0FU });
    state.screenColorMapPaint(rect, uint8_t { 0xFFU }, uint8_t { 0x00U });
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(map_spy.count(), 2);

    // Undo VmxLo paint -> restores per-cell low nibbles while keeping VmxHi = 0xA.
    state.undo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xA2);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xA4);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xA6);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xA8);

    // Undo VmxHi paint -> restores all original bytes.
    state.undo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0x12);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0x34);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0x56);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0x78);

    // Redo both commands -> back to 0xAB across the rectangle.
    state.redo();
    state.redo();
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xAB);
}

void TestStateAndCommands::testFillMapRectIncrementalUndoRedoAndWrap()
{
    State state;
    state.setMapSize(QSize(4, 3));
    state.mapClear(0);
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state.setColorForPen(State::PEN_FOREGROUND, 7);
    state.clearUndoStack();

    // Fill a 3x2 region starting at maxTiles() - 2 to verify wrap-around + color write.
    const int start_tile = state.maxTiles() - 2;
    state.mapFillRectIncremental(QRect(1, 1, 3, 2), start_tile);

    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), start_tile);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), start_tile + 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 1)), 0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 2)), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 2)), 3);
    QCOMPARE(state.getColorFromMap(QPoint(2, 2)), 7);
    // Cells outside the rectangle remain untouched.
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0);

    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 2)), 0);
    QCOMPARE(state.getColorFromMap(QPoint(2, 2)), static_cast<int>(State::TILE_COLORS_DEFAULT));

    state.redo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), start_tile);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 2)), 3);
    QCOMPARE(state.getColorFromMap(QPoint(2, 2)), 7);
}

void TestStateAndCommands::testInsertDeleteMapRowColumnMultiMapUndoRedo()
{
    State state;
    state.setMapSize(QSize(3, 2));
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state.mapAdd();
    state.setMapIndex(0);
    state.setColorForPen(State::PEN_FOREGROUND, 5);
    state.mapPaint(QPoint(2, 1), 42, false);
    state.setMapIndex(1);
    state.setColorForPen(State::PEN_FOREGROUND, 9);
    state.mapPaint(QPoint(1, 0), 77, false);
    state.clearUndoStack();

    // Insert row at 1: cell (2,1) in map 0 shifts to (2,2); new row 1 is blank.
    state.mapInsertRow(1);
    QCOMPARE(state.getMapSize(), QSize(3, 3));
    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(2, 2)), 5);
    state.setMapIndex(1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 77);

    // Insert column at 1: (2,2) in map 0 -> (3,2), (1,0) in map 1 -> (2,0).
    state.mapInsertColumn(1);
    QCOMPARE(state.getMapSize(), QSize(4, 3));
    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 2)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(3, 2)), 5);
    state.setMapIndex(1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 77);
    QCOMPARE(state.getColorFromMap(QPoint(2, 0)), 9);

    // Delete inserted column and row -> restores original positions.
    state.mapDeleteColumn(1);
    state.mapDeleteRow(1);
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 42);
    state.setMapIndex(1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 77);

    // Undo all four operations cleanly.
    state.undo();
    state.undo();
    state.undo();
    state.undo();
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 5);
}

void TestStateAndCommands::testMoveMapCommandUndoRedoAndColorPlanes()
{
    State state;
    state.setMapSize(QSize(2, 2));
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state.mapAdd();
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 3);

    // Stamp a distinctive tile and color on each of the 3 maps.
    for (int map_index = 0; map_index < 3; ++map_index) {
        state.setMapIndex(map_index);
        state.setColorForPen(State::PEN_FOREGROUND, map_index + 1);
        state.mapPaint(QPoint(0, 0), 10 + map_index, false);
    }
    state.setMapIndex(0);
    state.clearUndoStack();

    // Move map 0 -> 2: order becomes [1, 2, 0], active index follows to 2.
    state.mapMove(0, 2);
    QCOMPARE(state.getMapIndex(), 2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 10);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 1);

    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 11);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 2);

    state.setMapIndex(1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 12);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 3);

    // Undo restores [0, 1, 2].
    state.undo();
    state.setMapIndex(0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 10);
    state.setMapIndex(2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 12);

    // Redo moves back to [1, 2, 0].
    state.redo();
    state.setMapIndex(2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 10);
}

void TestStateAndCommands::testRenameMapUndoRedoMoveAndDelete()
{
    State state;
    state.mapAdd();
    state.mapAdd();
    state.clearUndoStack();

    QVERIFY(!state.hasCustomMapNames());
    QCOMPARE(state.getMapName(0), QString());

    state.mapRename(0, QStringLiteral("  Title Screen  "));
    state.mapRename(2, QStringLiteral("Boss Arena"));
    QVERIFY(state.hasCustomMapNames());
    QCOMPARE(state.getMapName(0), QStringLiteral("Title Screen"));
    QCOMPARE(state.getMapName(1), QString());
    QCOMPARE(state.getMapName(2), QStringLiteral("Boss Arena"));

    // Moving map 0 -> 2 keeps its custom name attached.
    state.mapMove(0, 2);
    QCOMPARE(state.getMapName(0), QString());
    QCOMPARE(state.getMapName(1), QStringLiteral("Boss Arena"));
    QCOMPARE(state.getMapName(2), QStringLiteral("Title Screen"));

    // Deleting a named map and undoing restores its exact custom name.
    state.setMapIndex(1);
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapName(1), QStringLiteral("Title Screen"));
    state.undo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapName(1), QStringLiteral("Boss Arena"));

    // Cloning via copyState preserves custom map names.
    State cloned;
    cloned.copyState(state);
    QCOMPARE(cloned.getMapName(1), QStringLiteral("Boss Arena"));
    QCOMPARE(cloned.getMapName(2), QStringLiteral("Title Screen"));

    // Undo move + both renames restores unnamed state.
    state.undo();
    state.undo();
    state.undo();
    QVERIFY(!state.hasCustomMapNames());
}

void TestStateAndCommands::testPasteTileReferencesOnlyPreservesCharsetPixels()
{
    State source_state;
    State::TileProperties tile_properties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
    source_state.setTileProperties(tile_properties);
    source_state.setTileCharIndex(0, 0, 0, 5, false);
    source_state.setTileCharIndex(0, 1, 0, 6, false);
    source_state.setTileCharIndex(0, 0, 1, 7, false);
    source_state.setTileCharIndex(0, 1, 1, 8, false);
    source_state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false); // writes into char 5

    State::CopyRange copy_range { };
    copy_range.offset = 0;
    copy_range.blockSize = 1;
    copy_range.count = 1;
    copy_range.skip = 0;
    copy_range.sourceRowWidth = 1;
    copy_range.type = State::CopyRange::TILES;
    copy_range.tileProperties = source_state.getTileProperties();
    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(source_state, copy_range);

    State dest_state;
    dest_state.setTileProperties(tile_properties);
    // Give char 5 in dest_state a distinct pixel pattern that must NOT be overwritten.
    dest_state.setTileCharIndex(2, 0, 0, 5, false);
    dest_state.tilePaint(2, QPoint(7, 7), State::PEN_FOREGROUND, false);
    const QByteArray dest_char5_before(reinterpret_cast<const char*>(dest_state.getCharAtIndex(5)), 8);
    dest_state.clearUndoStack();

    dest_state.paste(1, payload, /*tileRefsOnly=*/true);
    QCOMPARE(dest_state.getTileCharIndex(1, 0, 0), 5);
    QCOMPARE(dest_state.getTileCharIndex(1, 1, 0), 6);
    QCOMPARE(dest_state.getTileCharIndex(1, 0, 1), 7);
    QCOMPARE(dest_state.getTileCharIndex(1, 1, 1), 8);
    // Destination char 5 pixels must remain completely untouched.
    const QByteArray dest_char5_after(reinterpret_cast<const char*>(dest_state.getCharAtIndex(5)), 8);
    QCOMPARE(dest_char5_after, dest_char5_before);

    // Undo restores tile 1's prior char references.
    dest_state.undo();
    QVERIFY(dest_state.getTileCharIndex(1, 0, 0) != 5);
}

void TestStateAndCommands::test32x32ArbitraryTilesAndCommandsUndoRedo()
{
    QCOMPARE(State::MAX_TILE_WIDTH, 32);
    QCOMPARE(State::MAX_TILE_HEIGHT, 32);
    QCOMPARE(State::kMaxTileArea, 1024);

    // 1. Validate tile dimension boundary checks (1..32 x 1..32 accepted; 0 or 33 rejected).
    {
        State bounds_state;
        QVERIFY(bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(32, 32), 1 }));
        QVERIFY(bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(16, 25), 1 }));
        QVERIFY(bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(32, 1), 1 }));
        QVERIFY(bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(1, 32), 1 }));
        QVERIFY(!bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(33, 1), 1 }));
        QVERIFY(!bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(1, 33), 1 }));
        QVERIFY(!bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(0, 32), 1 }));
        QVERIFY(!bounds_state.setTilePropertiesDirect(State::TileProperties { QSize(32, 0), 1 }));
    }

    // 2. 32x32 Arbitrary Bitmap Hi-Res: PaintTileCommand (mergeable), RotateTileCommand, and ClearTileCommand.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1024);
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(2);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(2);
        std::vector<uint16_t> tile_table(2U * 1024U, uint16_t { 0U });
        for (size_t cell = 0U; cell < 1024U; ++cell) {
            tile_table[cell] = static_cast<uint16_t>(cell);
            tile_table[1024U + cell] = static_cast<uint16_t>(1023U - cell);
        }
        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tile_table,
            State::CHARACTER_MODE_BITMAP_HIRES,
            tile_screen_colors,
            { State::ScreenColorMapBuffer(2U, State::kDefaultScreenColor) }));
        state.clearUndoStack();

        const State::CharsetBuffer baseline_charset = state.charset();

        // PaintTileCommand: mergeable stroke at top-left (0, 0) and bottom-right (255, 255).
        state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, true);
        state.tilePaint(0, QPoint(255, 255), State::PEN_FOREGROUND, true);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charset()[0U], uint8_t { 0x80U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        state.undo();
        QCOMPARE(state.charset(), baseline_charset);
        state.redo();
        QCOMPARE(state.charset()[0U], uint8_t { 0x80U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        // Reset to a single top-left pixel (0, 0) and verify RotateTileCommand 90 deg CW twice.
        state.undo();
        state.clearUndoStack();
        state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
        const State::CharsetBuffer before_rotate = state.charset();
        QVERIFY(state.canRotateTile(0));

        state.tileRotate(0);
        // (0, 0) -> (255, 0): sub-cell (31, 0) == char 31, row 0, bit 0 (0x01).
        QCOMPARE(state.charset()[0U], uint8_t { 0x00U });
        QCOMPARE(state.charset()[31U * 8U + 0U], uint8_t { 0x01U });
        const State::CharsetBuffer after_rotate1 = state.charset();

        state.tileRotate(0);
        // (255, 0) -> (255, 255): sub-cell (31, 31) == char 1023, row 7, bit 0 (0x01).
        QCOMPARE(state.charset()[31U * 8U + 0U], uint8_t { 0x00U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        state.undo();
        QCOMPARE(state.charset(), after_rotate1);
        state.undo();
        QCOMPARE(state.charset(), before_rotate);
        state.redo();
        QCOMPARE(state.charset(), after_rotate1);

        // ClearTileCommand in Arbitrary mode zeroes tile 0's 1,024-entry _tileTable row and restores on undo.
        const std::vector<uint16_t> before_clear_table = state.tileTable();
        state.tileClear(0);
        for (size_t cell = 0U; cell < 1024U; ++cell) {
            QCOMPARE(state.tileTable()[cell], uint16_t { 0U });
            QCOMPARE(state.tileTable()[1024U + cell], static_cast<uint16_t>(1023U - cell));
        }
        state.undo();
        QCOMPARE(state.tileTable(), before_clear_table);
        state.redo();
        for (size_t cell = 0U; cell < 1024U; ++cell) {
            QCOMPARE(state.tileTable()[cell], uint16_t { 0U });
        }
    }

    // 3. 32x32 Formulaic Bitmap Hi-Res ClearTileCommand: captures full 8,192-byte vectorized _buffer.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1024);
        for (size_t i = 0U; i < charset.size(); ++i) {
            charset[i] = static_cast<uint8_t>((i * 17U + 3U) & 0xFFU);
        }
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(1),
            QSize(1, 1),
            { State::MapBuffer { 0U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::makeDefaultTileScreenColorsBuffer(1),
            { State::ScreenColorMapBuffer(1U, State::kDefaultScreenColor) }));
        state.clearUndoStack();

        const State::CharsetBuffer seeded = state.charset();
        state.tileClear(0);
        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, uint8_t { 0U });
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);
        state.redo();
        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, uint8_t { 0U });
        }
    }

    // 4. Formulaic Text Hi-Res 32x32 overflow (1,024 cells > 256 active chars):
    //    verifies CaptureTileBuffer() zero-initialization across Paint, Rotate, and Clear + undo/redo.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        State::CharsetBuffer seeded(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0U });
        for (size_t i = 0U; i < seeded.size(); ++i) {
            seeded[i] = static_cast<uint8_t>((i * 31U + 5U) & 0xFFU);
        }
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        // PaintTileCommand on valid top-left cell (0, 0) + undo/redo.
        state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
        const State::CharsetBuffer after_paint = state.charset();
        QCOMPARE(static_cast<uint8_t>(after_paint[0U] & 0x80U), uint8_t { 0x80U });
        state.undo();
        QCOMPARE(state.charset(), seeded);
        state.redo();
        QCOMPARE(state.charset(), after_paint);
        state.undo();
        QCOMPARE(state.charset(), seeded);

        // Rotate is refused on partial 32x32 Formulaic Text tiles (cells 256..1023 return -1)
        // so rotating cannot silently drop valid glyphs into unmapped slots.
        const int undo_count_before = state.getUndoStack()->count();
        const int undo_index_before = state.getUndoStack()->index();
        QVERIFY(!state.canRotateTile(0));
        state.tileRotate(0);
        QCOMPARE(state.charset(), seeded);
        QCOMPARE(state.getUndoStack()->count(), undo_count_before);
        QCOMPARE(state.getUndoStack()->index(), undo_index_before);

        // ClearTileCommand zeroes all 2,048 active charset bytes and undo restores exact seeded snapshot.
        state.tileClear(0);
        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, uint8_t { 0U });
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);
        state.redo();
        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, uint8_t { 0U });
        }
    }
}

void TestStateAndCommands::testFormulaicOverflowTileShiftUndoRedo()
{
    // Build a deterministic non-periodic 2 KiB charset where every byte has asymmetric
    // high/low bits so single-bit, 2-bit, and vertical byte shifts always mutate the buffer.
    State::CharsetBuffer seeded(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0U });
    for (size_t i = 0U; i < seeded.size(); ++i) {
        seeded[i] = static_cast<uint8_t>(((i * 53U + 19U) ^ (i >> 3U)) & 0xFFU);
    }
    // Ensure partial row 14 cells in 18x15 (chars 252..255) have opposite MSB/LSB bits
    // so horizontal wrap-around unambiguously distinguishes cross-cell vs self wrap,
    // and scanline 1 of char 255 has MSB=1, LSB=1 to test single-cell wrap in 17x16.
    seeded[252U * 8U + 0U] = 0x80U;
    seeded[255U * 8U + 0U] = 0x03U;
    seeded[255U * 8U + 1U] = 0x81U;

    auto verify_all_four_shifts_lossless = [&](const QSize& tile_size, bool is_multicolor) {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { tile_size, 1, State::TILE_LAYOUT_FORMULA, 0 }));
        if (is_multicolor) {
            state.setMulticolorModeDirect(true);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
            state.setPenColorDirect(State::PEN_FOREGROUND, 12U);
            QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
        } else {
            state.setMulticolorModeDirect(false);
            QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
        }
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        auto check_direction = [&](auto shift_action) {
            shift_action(state);
            const State::CharsetBuffer after_shift = state.charset();
            QVERIFY(after_shift != seeded);

            state.undo();
            QCOMPARE(state.charset(), seeded);

            state.redo();
            QCOMPARE(state.charset(), after_shift);

            state.undo();
            QCOMPARE(state.charset(), seeded);
        };

        check_direction([](State& target) { target.tileShiftLeft(0); });
        check_direction([](State& target) { target.tileShiftRight(0); });
        check_direction([](State& target) { target.tileShiftUp(0); });
        check_direction([](State& target) { target.tileShiftDown(0); });
    };

    // (1) 17x16 Formulaic Text Hi-Res: 17 * 15 = 255, so row 15 has a single valid cell (0, 15) == char 255
    //     and columns 1..16 have 15 valid cells (y = 0..14) while column 0 has 16 valid cells (y = 0..15).
    verify_all_four_shifts_lossless(QSize(17, 16), false);
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(17, 16), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        // Single-cell row 15 (char 255, scanline 1 == 0x81): ShiftLeft rotates cyclically -> 0x03.
        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[255U * 8U + 1U], uint8_t { 0x03U });
        state.undo();
        QCOMPARE(state.charset(), seeded);

        // Single-cell row 15 (char 255, scanline 1 == 0x81): ShiftRight rotates cyclically -> 0xC0.
        state.tileShiftRight(0);
        QCOMPARE(state.charset()[255U * 8U + 1U], uint8_t { 0xC0U });
        state.undo();
        QCOMPARE(state.charset(), seeded);

        // Column 1 has valid cells y = 0..14 (chars 1, 18, ..., 239): ShiftUp wraps char 1 top -> char 239 bottom.
        state.tileShiftUp(0);
        QCOMPARE(state.charset()[239U * 8U + 7U], seeded[1U * 8U + 0U]);
        QCOMPARE(state.charset()[255U * 8U + 7U], seeded[0U * 8U + 0U]);
        state.undo();
        QCOMPARE(state.charset(), seeded);

        // ShiftDown wraps char 239 bottom -> char 1 top, and char 255 bottom -> char 0 top.
        state.tileShiftDown(0);
        QCOMPARE(state.charset()[1U * 8U + 0U], seeded[239U * 8U + 7U]);
        QCOMPARE(state.charset()[0U * 8U + 0U], seeded[255U * 8U + 7U]);
        state.undo();
        QCOMPARE(state.charset(), seeded);
    }

    // (2) 18x15 Formulaic Text (Hi-Res & Multicolor): 18 * 14 = 252, so row 14 has 4 valid cells
    //     (chars 252..255) and 14 invalid cells; horizontal shifts must wrap across chars 252..255.
    verify_all_four_shifts_lossless(QSize(18, 15), false);
    verify_all_four_shifts_lossless(QSize(18, 15), true);
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(18, 15), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        // Row 14, scanline 0: char 252 == 0x80 (MSB=1, LSB=0), char 255 == 0x03 (MSB=0, LSB=1).
        // ShiftLeft wraps char 252's MSB into char 255's LSB: (0x03 << 1) | 1 == 0x07.
        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[255U * 8U + 0U], uint8_t { 0x07U });
        state.undo();
        QCOMPARE(state.charset(), seeded);

        // ShiftRight wraps char 255's LSB into char 252's MSB: (0x80 >> 1) | 0x80 == 0xC0.
        state.tileShiftRight(0);
        QCOMPARE(state.charset()[252U * 8U + 0U], uint8_t { 0xC0U });
        state.undo();
        QCOMPARE(state.charset(), seeded);
    }

    // (3) 32x32 Formulaic Text Hi-Res: rows 0..7 are full valid rows, rows 8..31 are completely empty,
    //     and every column x has 8 valid cells y = 0..7 (chars x .. 224 + x).
    verify_all_four_shifts_lossless(QSize(32, 32), false);
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        state.tileShiftUp(0);
        for (int col = 0; col < 32; ++col) {
            const size_t top_char = static_cast<size_t>(col);
            const size_t bottom_char = static_cast<size_t>(7 * 32 + col);
            QCOMPARE(state.charset()[bottom_char * 8U + 7U], seeded[top_char * 8U + 0U]);
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);

        state.tileShiftDown(0);
        for (int col = 0; col < 32; ++col) {
            const size_t top_char = static_cast<size_t>(col);
            const size_t bottom_char = static_cast<size_t>(7 * 32 + col);
            QCOMPARE(state.charset()[top_char * 8U + 0U], seeded[bottom_char * 8U + 7U]);
        }
        state.undo();
        QCOMPARE(state.charset(), seeded);
    }
}

void TestStateAndCommands::testEcmHasAliasedSubCharsAbove8x8()
{
    // 1. ECM + Formulaic interleaved == 1: 8x8 (64 chars) is non-aliased; 9x8 (72) and 10x10 (100) alias!
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(8, 8), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!state.hasAliasedSubChars(0));
        QVERIFY(state.canRotateTile(0));

        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(9, 8), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(state.hasAliasedSubChars(0));
        QVERIFY(!state.canRotateTile(0));

        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(10, 10), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(state.hasAliasedSubChars(0));
        QVERIFY(!state.canRotateTile(0));

        // Char 0 and char 64 alias physical glyph slot 0; tileInvert must invert slot 0 ONCE (not twice!).
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        std::fill_n(charset.data(), 8U, uint8_t { 0xAAU });
        state.setCharsetBytes(charset.data(), charset.size());
        state.clearUndoStack();

        state.tileInvert(0);
        for (size_t row = 0U; row < 8U; ++row) {
            QCOMPARE(state.charset()[row], uint8_t { 0x55U });
        }
        state.undo();
        for (size_t row = 0U; row < 8U; ++row) {
            QCOMPARE(state.charset()[row], uint8_t { 0xAAU });
        }
        state.redo();
        for (size_t row = 0U; row < 8U; ++row) {
            QCOMPARE(state.charset()[row], uint8_t { 0x55U });
        }
    }

    // 2. Contrast: 10x10 Formulaic Hi-Res has 256 unique physical glyphs, so 100 chars never alias.
    {
        State hires_state;
        hires_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        QVERIFY(hires_state.setTilePropertiesDirect(State::TileProperties { QSize(10, 10), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!hires_state.hasAliasedSubChars(0));
        QVERIFY(hires_state.canRotateTile(0));
    }
}

void TestStateAndCommands::testTileAtlasCacheMemoryCapsAndNoAllocSync()
{
    QCOMPARE(TileAtlasCache::kMaxAtlasPixels, 16ULL * 1024ULL * 1024ULL);
    QCOMPARE(TileAtlasCache::kMaxColorLayerPixels, 4ULL * 1024ULL * 1024ULL);

    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(0);

    auto configure_arbitrary_state = [](
                                         State& target_state,
                                         State::CharacterMode mode,
                                         int tile_width,
                                         int tile_height,
                                         int tile_count) {
        const int char_count = State::isBitmapMode(mode) ? 16 : 256;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(char_count);
        std::fill_n(charset.data(), 8U, uint8_t { 0xFFU });
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(
            State::isBitmapMode(mode) ? tile_count : State::TILE_COLORS_BUFFER_SIZE);
        std::vector<uint16_t> tile_table(
            static_cast<size_t>(tile_count) * static_cast<size_t>(tile_width * tile_height),
            uint16_t { 0U });
        State::TileScreenColorsBuffer tile_screen_colors;
        std::vector<State::ScreenColorMapBuffer> screen_maps;
        if (State::isBitmapMode(mode)) {
            tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(tile_count);
            screen_maps.emplace_back(1U, State::kDefaultScreenColor);
        }
        return target_state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(1, 1),
            { State::MapBuffer { 0U } },
            { },
            State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, tile_count },
            std::move(tile_table),
            mode,
            std::move(tile_screen_colors),
            std::move(screen_maps));
    };

    TileAtlasCache cache;
    State state;

    // (1) Exact 16 MiB color-layer boundary: 64 tiles of 32x32 -> 4096x1024 = 4M px (both caps pass).
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(!cache.atlasImage().isNull());
    QCOMPARE(cache.atlasImage().size(), QSize(4096, 1024));
    QCOMPARE(cache.lastSyncedTileCount(), 64);

    const QImage& layer64 = cache.atlasImageForColor(state, 2);
    QVERIFY(!layer64.isNull());
    QCOMPARE(layer64.size(), QSize(4096, 1024));
    QVERIFY(cache.isColorLayerInitialized(2));

    // (2) Just over 16 MiB color-layer cap (65 tiles of 32x32 -> 4096x1280 = 5M px):
    //     atlasImageForColor() clears color layers and returns null WITHOUT rebuilding base _atlas.
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 65));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    const QImage& layer65 = cache.atlasImageForColor(state, 2);
    QVERIFY(layer65.isNull());
    QVERIFY(!cache.isColorLayerInitialized(2));
    // Base _atlas was NOT rebuilt by atlasImageForColor() (still 4096x1024 from step 1).
    QCOMPARE(cache.atlasImage().size(), QSize(4096, 1024));
    QCOMPARE(cache.lastSyncedTileCount(), 64);

    // Explicit sync() builds the 20 MiB base _atlas cleanly.
    cache.sync(state);
    QCOMPARE(cache.atlasImage().size(), QSize(4096, 1280));
    QCOMPARE(cache.lastSyncedTileCount(), 65);

    // (2b) Growing from 64 to 65 tiles of 32x32 in Text PER_CHAR and calling sync() directly
    //      (without calling atlasImageForColor()) must immediately release stale _colorLayers.
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    cache.sync(state);
    QVERIFY(!cache.atlasImageForColor(state, 2).isNull());
    QVERIFY(cache.isColorLayerInitialized(2));

    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 65));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(!cache.isColorLayerInitialized(2));
    QCOMPARE(cache.atlasImage().size(), QSize(4096, 1280));
    QCOMPARE(cache.lastSyncedTileCount(), 65);

    // (2c) Public clearColorLayers() releases only color layers while preserving base _atlas;
    //      public clear() releases both base _atlas and color layers and marks all tiles dirty.
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    cache.sync(state);
    QVERIFY(!cache.atlasImageForColor(state, 2).isNull());
    QVERIFY(cache.isColorLayerInitialized(2));

    cache.clearColorLayers();
    QVERIFY(!cache.isColorLayerInitialized(2));
    QVERIFY(!cache.atlasImage().isNull());

    QVERIFY(!cache.atlasImageForColor(state, 2).isNull());
    QVERIFY(cache.isColorLayerInitialized(2));
    cache.clear();
    QVERIFY(!cache.isColorLayerInitialized(2));
    QVERIFY(cache.atlasImage().isNull());
    QVERIFY(cache.isTileDirty(0));
    QCOMPARE(cache.lastSyncedTileCount(), 0);

    // (3) Exact 64 MiB base-atlas boundary: 256 tiles of 32x32 -> 4096x4096 = 16M px.
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 256));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));

    // (4) Over 64 MiB base-atlas cap: 257 tiles (72 MiB), 1,024 Text PER_CHAR tiles (256 MiB),
    //     and 4,096 Bitmap tiles (1 GiB) must release _atlas and complete without allocating.
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 257));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(!cache.isTileDirty(0));
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 32, 32, 1024));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_BITMAP_HIRES, 32, 32, 4096));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(!cache.isTileDirty(0));
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    // (5) Shrinking back to 2x2 (4 tiles) resumes normal atlas caching and reverse-index
    //     sibling invalidation on next sync().
    QVERIFY(configure_arbitrary_state(state, State::CHARACTER_MODE_HIRES, 2, 2, 4));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(!cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 4);
    cache.markTileDirty(0);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 4);
    cache.markTilesDirtyForChars(0, 1, state);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 4);

    // (6) rasterizeTile() clears Formulaic overflow sub-cells (char_index < 0) with background_rgb
    //     rather than leaking stale foreground pixels from a reused atlas buffer.
    {
        State overflow_state;
        TileAtlasCache overflow_cache;
        QVERIFY(configure_arbitrary_state(overflow_state, State::CHARACTER_MODE_HIRES, 17, 16, 1));
        overflow_state.setPenColorDirect(State::PEN_BACKGROUND, 6U);
        overflow_state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        overflow_cache.sync(overflow_state);
        QVERIFY(!overflow_cache.atlasImage().isNull());
        const QSize reused_size = overflow_cache.atlasImage().size();

        // In Arbitrary mode, sub-cell (16, 15) references char 0 (all 0xFF = foreground color 1).
        const QRgb foreground_rgb = qPremultiply(Palette::getColor(1).rgba());
        const QRgb background6_rgb = qPremultiply(Palette::getColor(6).rgba());
        const QRgb background2_rgb = qPremultiply(Palette::getColor(2).rgba());
        QCOMPARE(overflow_cache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), foreground_rgb);

        // Switch to Formulaic 17x16 (same atlas dimensions -> buffer reused in place!):
        // sub-cells 0..255 are valid, while sub-cells 256..271 (including (16, 15)) return -1.
        QVERIFY(overflow_state.setTilePropertiesDirect(
            State::TileProperties { QSize(17, 16), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        State::CharsetBuffer full_chars(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0xFFU });
        overflow_state.setCharsetBytes(full_chars.data(), full_chars.size());
        overflow_cache.sync(overflow_state);
        QCOMPARE(overflow_cache.atlasImage().size(), reused_size);
        QCOMPARE(overflow_cache.atlasImage().pixel(4, 4), foreground_rgb);
        QCOMPARE(overflow_cache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), background6_rgb);

        // Mutating background pen to color 2 and re-syncing must update overflow cells cleanly.
        overflow_state.setPenColorDirect(State::PEN_BACKGROUND, 2U);
        overflow_cache.sync(overflow_state);
        QCOMPARE(overflow_cache.atlasImage().pixel(4, 4), foreground_rgb);
        QCOMPARE(overflow_cache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), background2_rgb);
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testDocumentImageRenderer64BitOverflowGuard()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // (1) 4096x4096 map with 32x32 tiles -> 1,048,576 x 1,048,576 px (overflows 32-bit int):
    //     renderMap() returns null QImage and exportPNG() returns ErrorCode::InvalidDimensions.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
        QVERIFY(state.replaceMap(QSize(4096, 4096), State::MapBuffer(4096U * 4096U, uint16_t { 0U })));

        const QImage overflow_map = DocumentImageRenderer::renderMap(state, false);
        QVERIFY(overflow_map.isNull());

        const QString png_path = temp_dir.filePath(QStringLiteral("huge_map.png"));
        const vchar64::Result<void> png_result = state.exportPNG(
            png_path,
            /*exportTileset=*/false,
            /*exportMap=*/true,
            /*transparentBackground=*/false,
            /*exportAllMaps=*/false);
        QVERIFY(!png_result.isOk());
        QCOMPARE(png_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // (2) 40x40 map with 32x32 tiles -> 10,240 x 10,240 x 4 = 400 MiB > 256 MiB cap: returns null.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
        QVERIFY(state.replaceMap(QSize(40, 40), State::MapBuffer(40U * 40U, uint16_t { 0U })));
        QVERIFY(DocumentImageRenderer::renderMap(state, false).isNull());
    }

    // (3) renderTileset() on 4,096 tiles (1 GiB) and 1,025 tiles (256.25 MiB) of 32x32: returns null.
    auto configure_bitmap_tiles_state = [](State& target, int tile_count) {
        return target.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1),
            State::makeDefaultTileColorsBuffer(tile_count),
            QSize(1, 1),
            { State::MapBuffer { 0U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, tile_count },
            std::vector<uint16_t>(static_cast<size_t>(tile_count) * 1024U, uint16_t { 0U }),
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::makeDefaultTileScreenColorsBuffer(tile_count),
            { State::ScreenColorMapBuffer(1U, State::kDefaultScreenColor) });
    };

    {
        State state4096;
        QVERIFY(configure_bitmap_tiles_state(state4096, 4096));
        QVERIFY(DocumentImageRenderer::renderTileset(state4096, false).isNull());

        State state1025;
        QVERIFY(configure_bitmap_tiles_state(state1025, 1025));
        QVERIFY(DocumentImageRenderer::renderTileset(state1025, false).isNull());
    }

    // (4) Under cap: 64 tiles of 32x32 -> 256 x 16,384 (16 MiB) succeeds cleanly.
    {
        State state64;
        QVERIFY(configure_bitmap_tiles_state(state64, 64));
        const QImage tileset_image = DocumentImageRenderer::renderTileset(state64, false);
        QVERIFY(!tileset_image.isNull());
        QCOMPARE(tileset_image.size(), QSize(256, 16384));
    }
}

void TestStateAndCommands::testPerCharDefColorBuffersUndoAndMixedMulticolorSubChars()
{
    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 2 }));
    // Tile 0 uses chars [1, 2, 3, 4]; Tile 1 shares only char 1 at (0,0) and uses unique [10, 11, 12] elsewhere.
    state.setTileCharIndex(0, 0, 0, 1);
    state.setTileCharIndex(0, 1, 0, 2);
    state.setTileCharIndex(0, 0, 1, 3);
    state.setTileCharIndex(0, 1, 1, 4);
    state.setTileCharIndex(1, 0, 0, 1);
    state.setTileCharIndex(1, 1, 0, 10);
    state.setTileCharIndex(1, 0, 1, 11);
    state.setTileCharIndex(1, 1, 1, 12);
    state.clearUndoStack();

    // Mixed Hi-Res (color 3 < 8) on char 1 and Multicolor (color 10 >= 8) on char 2 inside the SAME 2x2 tile.
    QSignalSpy char_color_spy(&state, &State::charColorUpdated);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 3, 1);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 10, 2);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 5, 3);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 6, 4);
    QCOMPARE(char_color_spy.count(), 4);
    QVERIFY(state.hasNonDefaultCharColors());

    QVERIFY(!state.shouldBeDisplayedInMulticolorForChar(1));
    QVERIFY(state.shouldBeDisplayedInMulticolorForChar(2));
    QVERIFY(!state.shouldBeDisplayedInMulticolorForChar(3));
    QVERIFY(!state.shouldBeDisplayedInMulticolorForChar(4));

    // canRotateTile returns false because sub-char 2 is Multicolor even though lead char 1 is Hi-Res!
    QVERIFY(!state.canRotateTile(0));

    // WriteTilePixelPen & tileGetPen resolve per-sub-char mode:
    // (0, 0) in char 1 is Hi-Res (1 bit), (8, 0) in char 2 is Multicolor (2-bit pair).
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    QCOMPARE(state.charset()[1U * 8U], uint8_t { 0x80U });
    QCOMPARE(state.tileGetPen(0, QPoint(0, 0)), 1);

    state.tilePaint(0, QPoint(8, 0), State::PEN_MULTICOLOR2, false); // pen 2 -> bits 10 at [7:6] = 0x80
    QCOMPARE(state.charset()[2U * 8U], uint8_t { 0x80U });
    QCOMPARE(state.tileGetPen(0, QPoint(8, 0)), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(state.tileGetPen(0, QPoint(9, 0)), static_cast<int>(State::PEN_MULTICOLOR2));

    // _tileFlipHorizontally reverses 1bpp bits on Hi-Res sub-char 1 (0x80 -> 0x01)
    // and 2bpp pairs on Multicolor sub-char 2 (0x80 -> 0x02), then swaps left/right!
    state.tileFlipHorizontally(0);
    // After reversing and swapping char 1 <-> char 2:
    // char 1 now holds reversed char 2 (0x02), char 2 now holds reversed char 1 (0x01).
    QCOMPARE(state.charset()[1U * 8U], uint8_t { 0x02U });
    QCOMPARE(state.charset()[2U * 8U], uint8_t { 0x01U });
    // Undo restores exact pre-flip bytes without re-reversing under the opposite bit-depth!
    state.undo();
    QCOMPARE(state.charset()[1U * 8U], uint8_t { 0x80U });
    QCOMPARE(state.charset()[2U * 8U], uint8_t { 0x80U });
    state.redo();
    QCOMPARE(state.charset()[1U * 8U], uint8_t { 0x02U });
    QCOMPARE(state.charset()[2U * 8U], uint8_t { 0x01U });
    state.undo();
    state.clearUndoStack();

    // If all 4 sub-chars become Hi-Res, canRotateTile(0) becomes true.
    state.setColorForPenForChar(State::PEN_FOREGROUND, 2, 2);
    QVERIFY(state.canRotateTile(0));

    // SetColorCommand::_isCharTarget undo/redo remains deterministic even while in a different ForegroundColorMode!
    state.setColorForPenForChar(State::PEN_FOREGROUND, 14, 2);
    QCOMPARE(state.charColors()[2], uint8_t { 14U });
    const int global_foreground_before = state.getGlobalColorForPen(State::PEN_FOREGROUND);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    state.undo(); // runs while in GLOBAL mode: must revert _charColors[2] -> 2 without touching global pen!
    QCOMPARE(state.charColors()[2], uint8_t { 2U });
    QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), global_foreground_before);
    state.redo(); // runs while in GLOBAL mode: must re-apply _charColors[2] -> 14 without touching global pen!
    QCOMPARE(state.charColors()[2], uint8_t { 14U });
    QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), global_foreground_before);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);

    // DetachSharedTileCharsCommand clones char 1's color & material into the detached slot and restores on undo.
    state.setCharMaterial(1, 9U);
    const int detached = state.tileDetachSharedChars(1);
    QCOMPARE(detached, 1);
    const int detached_char = state.getTileCharIndex(1, 0, 0);
    QVERIFY(detached_char != 1);
    QCOMPARE(state.charColors()[static_cast<size_t>(detached_char)], uint8_t { 3U });
    QCOMPARE(state.getCharMaterial(detached_char), uint8_t { 9U });
    state.undo();
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 1);
    QCOMPARE(state.charColors()[static_cast<size_t>(detached_char)], State::TILE_COLORS_DEFAULT);
    QCOMPARE(state.getCharMaterial(detached_char), uint8_t { 0U });

    // Bitmap _charScreenColors + SetCharacterModeCommand lossless undo/redo across Bitmap <-> Text.
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.charScreenColors().size(), static_cast<size_t>(state.activeCharCount()));
    state.setColorForPenForChar(State::PEN_MULTICOLOR1, 13, 1);
    state.setColorForPenForChar(State::PEN_MULTICOLOR2, 4, 1);
    QCOMPARE(state.getScreenColorForChar(1), uint8_t { 0xD4U });
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QVERIFY(state.charScreenColors().empty());
    state.undo(); // back to BITMAP_MULTICOLOR
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.getScreenColorForChar(1), uint8_t { 0xD4U });

    // copyState, reset, and assignImportedBuffers isolation.
    State copy;
    copy.copyState(state);
    QCOMPARE(copy.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(copy.charColors()[1], uint8_t { 3U });
    QCOMPARE(copy.getScreenColorForChar(1), uint8_t { 0xD4U });
    QCOMPARE(copy.getCharMaterial(1), uint8_t { 9U });

    copy.reset();
    QVERIFY(!copy.hasNonDefaultCharColors());
    QVERIFY(!copy.hasNonDefaultCharMaterials());
    QVERIFY(copy.charScreenColors().empty());

    QVERIFY(state.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(256),
        State::makeDefaultTileColorsBuffer(),
        QSize(4, 4),
        State::MapBuffer(16U, uint16_t { 0U })));
    QVERIFY(!state.hasNonDefaultCharColors());
    QVERIFY(!state.hasNonDefaultCharMaterials());
}

void TestStateAndCommands::testShiftTileLeftAndRightPerCharDefMixedFocusUndo()
{
    State state;
    state.resetCharsetBuffer();
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
    state.setTileCharIndex(0, 0, 0, 1);
    state.setTileCharIndex(0, 1, 0, 2);

    // Sub-char 1 is Hi-Res (color 3 < 8); sub-char 2 is Multicolor (color 10 >= 8).
    state.setCharColorDirect(1, 3U);
    state.setCharColorDirect(2, 10U);

    State::CharsetBuffer charset = state.charset();
    static constexpr std::array<uint8_t, 8> kChar1Original = { 0x81U, 0x42U, 0x24U, 0x18U, 0xA5U, 0x5AU, 0xF0U, 0x0FU };
    static constexpr std::array<uint8_t, 8> kChar2Original = { 0xC3U, 0x3CU, 0x99U, 0x66U, 0x80U, 0x01U, 0xB4U, 0x4BU };
    std::copy(kChar1Original.begin(), kChar1Original.end(), charset.begin() + 1U * 8U);
    std::copy(kChar2Original.begin(), kChar2Original.end(), charset.begin() + 2U * 8U);
    state.setCharsetBytes(charset.data(), charset.size());
    state.clearUndoStack();

    const State::CharsetBuffer expected_original = state.charset();

    // 1. Shift Left while Multicolor sub-char 2 is focused (2-bit shift), then focus Hi-Res sub-char 1 before undo.
    state.setCharIndex(2);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.tileShiftLeft(0);
    QVERIFY(state.charset() != expected_original);

    state.setCharIndex(1);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.undo();
    QCOMPARE(state.charset(), expected_original);

    // 2. Shift Right while Multicolor sub-char 2 is focused (2-bit shift), then focus Hi-Res sub-char 1 before undo.
    state.setCharIndex(2);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.tileShiftRight(0);
    QVERIFY(state.charset() != expected_original);

    state.setCharIndex(1);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.undo();
    QCOMPARE(state.charset(), expected_original);

    // 3. Reverse focus transition: Shift Left & Right while Hi-Res sub-char 1 is focused (1-bit shift),
    // then switch focus to Multicolor sub-char 2 before undo.
    state.setCharIndex(1);
    state.tileShiftLeft(0);
    QVERIFY(state.charset() != expected_original);
    state.setCharIndex(2);
    state.undo();
    QCOMPARE(state.charset(), expected_original);

    state.setCharIndex(1);
    state.tileShiftRight(0);
    QVERIFY(state.charset() != expected_original);
    state.setCharIndex(2);
    state.undo();
    QCOMPARE(state.charset(), expected_original);
}

void TestStateAndCommands::testPerCharDefRenderersAndTileAtlasCacheInvalidation()
{
    static constexpr std::array<State::CharacterMode, 5> kCharacterModes = {
        State::CHARACTER_MODE_HIRES,
        State::CHARACTER_MODE_MULTICOLOR,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
    };

    for (const State::CharacterMode mode : kCharacterModes) {
        State state;
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(mode);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 5U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);

        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 }));
        // Tile 0: [char 1, char 2] (or [char 1, char 65] in ECM to test bank 1 + physical slot 1)
        const int second_char = (mode == State::CHARACTER_MODE_EXTENDED_COLOR) ? 65 : 2;
        state.setTileCharIndex(0, 0, 0, 1);
        state.setTileCharIndex(0, 1, 0, second_char);
        state.setTileCharIndex(1, 0, 0, 3);
        state.setTileCharIndex(1, 1, 0, 4);

        // Set distinct non-zero glyphs for chars 1, 2, 3, 4.
        std::vector<uint8_t> charset = state.charset();
        std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0xFFU });
        std::fill_n(charset.data() + 2U * 8U, 8U, uint8_t { 0xFFU });
        std::fill_n(charset.data() + 3U * 8U, 8U, uint8_t { 0xAAU });
        std::fill_n(charset.data() + 4U * 8U, 8U, uint8_t { 0x55U });
        state.setCharsetBytes(charset.data(), charset.size());

        // Distinct per-char colors (in Text MC: char 1 = Hi-Res 2, char 2 = Multicolor 12).
        state.setCharColorDirect(1, 2U);
        state.setCharColorDirect(second_char, 12U);
        state.setCharColorDirect(3, 6U);
        state.setCharColorDirect(4, 14U);
        if (State::isBitmapMode(mode)) {
            state.setCharScreenColorDirect(1, 0x31U);
            state.setCharScreenColorDirect(second_char, 0x9AU);
            state.setCharScreenColorDirect(3, 0x42U);
            state.setCharScreenColorDirect(4, 0x8EU);
        }

        // Verify DocumentImageRenderer and TileAtlasCache produce identical pixels for Tile 0.
        QImage doc_image(16, 8, QImage::Format_ARGB32);
        doc_image.fill(0U);
        DocumentImageRenderer::drawTileToImage(state, doc_image, 0, 0, 0, 2, 1, false);

        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.lastSyncedTileCount(), 2);
        // Zero _colorLayers initialized in PER_CHAR_DEF!
        for (int color_index = 0; color_index < 16; ++color_index) {
            QVERIFY(!cache.isColorLayerInitialized(color_index));
        }

        const QRect tile0_rect = cache.sourceRectForTile(0);
        const QImage atlas_tile0 = cache.atlasImage().copy(tile0_rect).convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(atlas_tile0, doc_image);

        // Verify the two sub-chars inside Tile 0 actually rendered with DIFFERENT colors!
        QVERIFY(doc_image.pixel(0, 0) != doc_image.pixel(8, 0));

        // Mutating char 1 color via setColorForPenForChar + markTilesDirtyForChars must NOT thrash Tile 1!
        state.setColorForPenForChar(State::PEN_FOREGROUND, 15, 1);
        cache.markTilesDirtyForChars(1, 1, state);
        cache.sync(state);
        QCOMPARE(cache.lastSyncedTileCount(), 1);

        // In ECM, updating char 65 (bank 1, effectiveCharIndex == 1) invalidates Tile 0 via reverse index.
        if (mode == State::CHARACTER_MODE_EXTENDED_COLOR) {
            state.setColorForPenForChar(State::PEN_FOREGROUND, 9, 65);
            cache.markTilesDirtyForChars(65, 1, state);
            cache.sync(state);
            QCOMPARE(cache.lastSyncedTileCount(), 1);
        }
    }
}

void TestStateAndCommands::testCharMaterialsTileTagsAndTileNamesCommandsLifecycle()
{
    State state;
    QVERIFY(state.charMaterials().empty());
    QVERIFY(state.tileTags().empty());
    QVERIFY(state.tileNames().empty());
    QVERIFY(!state.hasNonDefaultCharMaterials());
    QVERIFY(!state.hasNonDefaultTileTags());
    QVERIFY(!state.hasNonDefaultTileNames());

    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 }));
    state.clearUndoStack();

    // SetCharMaterialCommand (4-bit masked) + Undo/Redo + lazy-empty return.
    QSignalSpy material_spy(&state, &State::charMaterialUpdated);
    state.setCharMaterial(5, 0x2DU); // masked to 0x0D (13)
    QCOMPARE(state.getCharMaterial(5), uint8_t { 13U });
    QVERIFY(state.hasNonDefaultCharMaterials());
    QCOMPARE(material_spy.count(), 1);
    state.undo();
    QCOMPARE(state.getCharMaterial(5), uint8_t { 0U });
    QVERIFY(state.charMaterials().empty());
    state.redo();
    QCOMPARE(state.getCharMaterial(5), uint8_t { 13U });

    // SetTileTagCommand + Undo/Redo.
    QSignalSpy tag_spy(&state, &State::tileTagUpdated);
    state.setTileTag(1, 0xABU);
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });
    QVERIFY(state.hasNonDefaultTileTags());
    QCOMPARE(tag_spy.count(), 1);
    state.undo();
    QCOMPARE(state.getTileTag(1), uint8_t { 0U });
    QVERIFY(state.tileTags().empty());
    state.redo();
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });

    // SetTileNameCommand: 32-char truncation + printable ASCII sanitization + Undo/Redo.
    QSignalSpy name_spy(&state, &State::tileNameUpdated);
    state.setTileName(1, QStringLiteral("  Wall\x01\n\t_123456789012345678901234567890  "));
    QCOMPARE(state.getTileName(1).size(), State::kMaxTileNameLength);
    QCOMPARE(state.getTileName(1), QStringLiteral("Wall_123456789012345678901234567"));
    QVERIFY(state.hasNonDefaultTileNames());
    QCOMPARE(name_spy.count(), 1);
    state.undo();
    QCOMPARE(state.getTileName(1), QString());
    QVERIFY(state.tileNames().empty());
    state.redo();
    QCOMPARE(state.getTileName(1), QStringLiteral("Wall_123456789012345678901234567"));

    // AddTileCommand (duplicate tile 1) shifts tile 2 -> tile 3 and copies tag/name; Undo restores.
    state.setTileTag(2, 0x55U);
    state.setTileName(2, QStringLiteral("Exit"));
    state.tileDuplicate(1);
    QCOMPARE(state.maxTiles(), 4);
    QCOMPARE(state.getTileTag(2), uint8_t { 0xABU });
    QCOMPARE(state.getTileName(2), QStringLiteral("Wall_123456789012345678901234567"));
    QCOMPARE(state.getTileTag(3), uint8_t { 0x55U });
    QCOMPARE(state.getTileName(3), QStringLiteral("Exit"));
    state.undo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getTileTag(2), uint8_t { 0x55U });
    QCOMPARE(state.getTileName(2), QStringLiteral("Exit"));

    // DeleteTileCommand deletes tile 1, shifts tile 2 -> tile 1; Undo restores tile 1 & tile 2.
    state.tileDelete(1);
    QCOMPARE(state.maxTiles(), 2);
    QCOMPARE(state.getTileTag(1), uint8_t { 0x55U });
    QCOMPARE(state.getTileName(1), QStringLiteral("Exit"));
    state.undo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });
    QCOMPARE(state.getTileName(1), QStringLiteral("Wall_123456789012345678901234567"));
    QCOMPARE(state.getTileTag(2), uint8_t { 0x55U });
    QCOMPARE(state.getTileName(2), QStringLiteral("Exit"));

    // SetTilePropertiesCommand shrinks tileCount to 1 and Undo restores tags & names!
    state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1 });
    QCOMPARE(state.maxTiles(), 1);
    QVERIFY(state.tileTags().empty());
    QVERIFY(state.tileNames().empty());
    state.undo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });
    QCOMPARE(state.getTileName(2), QStringLiteral("Exit"));

    // ExportProperties::addresses[6..7] defaults, equality, and filenameFixSuffix.
    State::ExportProperties export_properties1;
    State::ExportProperties export_properties2;
    QCOMPARE(export_properties1.addresses[6], uint16_t { 0x5400U });
    QCOMPARE(export_properties1.addresses[7], uint16_t { 0x5800U });
    QVERIFY(export_properties1 == export_properties2);
    export_properties2.addresses[6] = 0x5500U;
    QVERIFY(export_properties1 != export_properties2);
    export_properties2.addresses[6] = 0x5400U;
    export_properties2.addresses[7] = 0x5900U;
    QVERIFY(export_properties1 != export_properties2);
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/level.bin"), State::EXPORT_FEATURE_CHAR_MATERIALS),
        QStringLiteral("/tmp/level-materials.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/level-materials.bin"), State::EXPORT_FEATURE_TILE_TAGS),
        QStringLiteral("/tmp/level-tile-tags.bin"));

    // ActiveDocumentRelay forwards charColorUpdated, charMaterialUpdated, tileTagUpdated, tileNameUpdated.
    ActiveDocumentRelay relay;
    relay.setActiveState(&state);
    QSignalSpy relay_char_color(&relay, &ActiveDocumentRelay::charColorUpdated);
    QSignalSpy relay_char_material(&relay, &ActiveDocumentRelay::charMaterialUpdated);
    QSignalSpy relay_tile_tag(&relay, &ActiveDocumentRelay::tileTagUpdated);
    QSignalSpy relay_tile_name(&relay, &ActiveDocumentRelay::tileNameUpdated);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 7, 2);
    state.setCharMaterial(2, 4U);
    state.setTileTag(0, 77U);
    state.setTileName(0, QStringLiteral("Floor"));
    QCOMPARE(relay_char_color.count(), 1);
    QCOMPARE(relay_char_material.count(), 1);
    QCOMPARE(relay_tile_tag.count(), 1);
    QCOMPARE(relay_tile_name.count(), 1);
}

void TestStateAndCommands::testUtilsAsciiToScreenCodeC64AndAtari()
{
    QCOMPARE(utilsAsciiToScreenCode(nullptr, static_cast<quint8>('A')), quint8 { 0U });

    // C64 PETSCII screen codes.
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('@')), quint8 { 0x00U });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>(' ')), quint8 { 0x20U });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('0')), quint8 { 0x30U });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('a')), quint8 { 0x01U });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('z')), quint8 { 0x1AU });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('A')), quint8 { 0x41U });
    QCOMPARE(utilsAsciiToCommodore8Bit(static_cast<quint8>('Z')), quint8 { 0x5AU });
    QCOMPARE(utilsAsciiToCommodore8Bit(0x00U), quint8 { 0x80U }); // control -> +128
    QCOMPARE(utilsAsciiToCommodore8Bit(0xC5U), quint8 { 0xC5U }); // >= 128 passthrough

    // Atari ATASCII internal screen codes.
    QCOMPARE(utilsAsciiToAtari8Bit(0x00U), quint8 { 0x00U });
    QCOMPARE(utilsAsciiToAtari8Bit(0x1FU), quint8 { 0x00U });
    QCOMPARE(utilsAsciiToAtari8Bit(static_cast<quint8>(' ')), quint8 { 0x00U });
    QCOMPARE(utilsAsciiToAtari8Bit(static_cast<quint8>('A')), quint8 { 0x21U });
    QCOMPARE(utilsAsciiToAtari8Bit(static_cast<quint8>('_')), quint8 { 0x3FU });
    QCOMPARE(utilsAsciiToAtari8Bit(static_cast<quint8>('a')), quint8 { 0x61U });
    QCOMPARE(utilsAsciiToAtari8Bit(0xF0U), quint8 { 0xF0U });

    // State-dispatched wrapper routes default C64 through KeyMapPreset::kC64UpperScreen
    // ('A' -> 1) and Atari through utilsAsciiToAtari8Bit.
    State state;
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
    QCOMPARE(utilsAsciiToScreenCode(&state, static_cast<quint8>('A')), quint8 { 1U });
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);
    QCOMPARE(utilsAsciiToScreenCode(&state, static_cast<quint8>('A')), utilsAsciiToAtari8Bit(static_cast<quint8>('A')));
}

void TestStateAndCommands::testFileUtilsSessionRestoreFiltering()
{
    // Directly openable project/charset/map paths (case-insensitive).
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/game.vchar64proj")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/GAME.VCHAR64PROJ")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/charset.bin")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/charset.raw")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/font.fnt")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/dump.prg")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/font.64c")));
    QVERIFY(FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/level.ctm")));

    // Non-openable imported assets, placeholders, and embedded resources must be rejected.
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QString()));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("   ")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("untitled")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral(":/res/c64-chargen-uppercase.bin")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/art.png")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/art.jpg")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/pic.koa")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/pic.kla")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/snap.vsf")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/typeface.ttf")));
    QVERIFY(!FileUtils::isDirectlyOpenablePath(QStringLiteral("/tmp/typeface.otf")));

    const QStringList mixed = {
        QStringLiteral("/tmp/a.vchar64proj"),
        QStringLiteral("/tmp/art.png"),
        QStringLiteral("/tmp/snap.vsf"),
        QStringLiteral("/tmp/b.ctm"),
        QStringLiteral("/tmp/a.vchar64proj"),
        QStringLiteral("untitled"),
        QStringLiteral(":/res/c64-chargen-uppercase.bin"),
        QStringLiteral("/tmp/c.bin"),
    };
    const QStringList expected = {
        QStringLiteral("/tmp/a.vchar64proj"),
        QStringLiteral("/tmp/b.ctm"),
        QStringLiteral("/tmp/c.bin"),
    };
    QCOMPARE(FileUtils::filterSessionRestorePaths(mixed), expected);
}

void TestStateAndCommands::testSparsePaintMapDiagonalAndSelfOverlapUndoRedo()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    State::MapBuffer seed_map(512U * 512U, uint16_t { 7U });
    State::ColorMapBuffer seed_colors(512U * 512U, uint8_t { 3U });
    seed_map[0U] = 11U;
    seed_colors[0U] = 5U;
    seed_map[256U * 512U + 256U] = 19U;
    seed_colors[256U * 512U + 256U] = 9U;
    QVERIFY(state.replaceMap(QSize(512, 512), std::move(seed_map), std::move(seed_colors)));
    state.clearUndoStack();
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);

    // Paint a 260-cell diagonal stroke plus self-overlapping revisits of (0, 0) and (256, 256)
    // with merge = true: must stay O(stroke length) and keep the original pre-stroke values.
    QElapsedTimer timer;
    timer.start();
    state.mapPaint(QPoint(0, 0), 42, false);
    for (int i = 1; i <= 256; ++i) {
        state.mapPaint(QPoint(i, i), 42, true);
    }
    // Re-paint (0, 0) and (256, 256) inside the same merged stroke: must NOT overwrite saved before-cells!
    state.mapPaint(QPoint(0, 0), 42, true);
    state.mapPaint(QPoint(256, 256), 42, true);
    const qint64 elapsed_ms = timer.elapsed();
    QVERIFY2(
        elapsed_ms < 5000,
        qPrintable(QStringLiteral("Sparse diagonal paint took %1 ms (expected < 5000 ms)").arg(elapsed_ms)));
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 14);
    QCOMPARE(state.getTileIndexFromMap(QPoint(256, 256)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(256, 256)), 14);
    QCOMPARE(state.getTileIndexFromMap(QPoint(100, 100)), 42);
    QCOMPARE(state.getTileIndexFromMap(QPoint(10, 200)), 7); // untouched off-diagonal cell

    // Undo restores the ORIGINAL pre-stroke values (11/5 and 19/9), NOT the intermediate 42/14!
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 11);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 5);
    QCOMPARE(state.getTileIndexFromMap(QPoint(256, 256)), 19);
    QCOMPARE(state.getColorFromMap(QPoint(256, 256)), 9);
    QCOMPARE(state.getTileIndexFromMap(QPoint(100, 100)), 7);
    QCOMPARE(state.getColorFromMap(QPoint(100, 100)), 3);

    // Redo replays the exact final stroke values.
    state.redo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 14);
    QCOMPARE(state.getTileIndexFromMap(QPoint(256, 256)), 42);
    QCOMPARE(state.getColorFromMap(QPoint(256, 256)), 14);
    QCOMPARE(state.getTileIndexFromMap(QPoint(100, 100)), 42);
}

void TestStateAndCommands::testArbitraryPerTileSharedCharMulticolorEditing()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 }));
    state.resetCharsetBuffer();

    // Both tile 0 (Hi-Res fg=1 < 8) and tile 1 (Multicolor fg=9 >= 8) share physical char 5!
    state.setTileCharIndex(0, 0, 0, 5, false);
    state.setTileCharIndex(1, 0, 0, 5, false);
    state.setTileColorDirect(0, 1U); // Hi-Res (< 8)
    state.setTileColorDirect(1, 9U); // Multicolor (>= 8)
    state.clearUndoStack();

    // Painting tile 1 with PEN_MULTICOLOR1 (2bpp bits 01) writes a 2-bit pair into char 5.
    state.tilePaint(1, QPoint(0, 0), State::PEN_MULTICOLOR1);
    QCOMPARE(state.charset()[5U * 8U], uint8_t { 0x40U }); // bits 01_00_00_00
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), static_cast<int>(State::PEN_MULTICOLOR1));
    QCOMPARE(state.tileGetPen(1, QPoint(1, 0)), static_cast<int>(State::PEN_MULTICOLOR1));

    // Reading the same byte through tile 0 (Hi-Res 1bpp) reads individual 1bpp bits (0 or 1): x=0 is 0, x=1 is 1.
    QCOMPARE(state.tileGetPen(0, QPoint(0, 0)), 0);
    QCOMPARE(state.tileGetPen(0, QPoint(1, 0)), 1);

    // Painting tile 0 at (0, 0) with PEN_FOREGROUND sets ONLY bit 7 (1bpp), turning 0x40 -> 0xC0.
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND);
    QCOMPARE(state.charset()[5U * 8U], uint8_t { 0xC0U }); // bits 11_00_00_00
    QCOMPARE(state.tileGetPen(0, QPoint(0, 0)), 1);
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), static_cast<int>(State::PEN_FOREGROUND)); // 11 = FG in 2bpp!
}

void TestStateAndCommands::testPasteTilesEmptyCharsetAndMap16BitClamping()
{
    // 1. Pasting a TILES payload with an empty charset vector into an Arbitrary layout must not crash.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        state.setTileColorDirect(0, 2U);
        state.clearUndoStack();

        ClipboardPayload empty_charset_payload;
        empty_charset_payload.type = State::CopyRange::TILES;
        empty_charset_payload.offset = 0;
        empty_charset_payload.blockSize = 1;
        empty_charset_payload.skip = 0;
        empty_charset_payload.count = 1;
        empty_charset_payload.sourceRowWidth = 1;
        empty_charset_payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
        empty_charset_payload.tileTable = { 10U, 11U, 12U, 13U };
        empty_charset_payload.tileColors = { 9U, 9U, 9U, 9U };
        // Intentionally leave empty_charset_payload.charset empty!

        state.paste(1, empty_charset_payload);
        QCOMPARE(state.tileColors()[1], uint8_t { 9U });
        state.undo();
        QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(State::TILE_COLORS_DEFAULT));
    }

    // 2. Pasting a MAP payload with 16-bit tile indices exceeding target maxTiles() must clamp cleanly.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 0U, 0U, 0U }));
        state.clearUndoStack();

        ClipboardPayload map_payload;
        map_payload.type = State::CopyRange::MAP;
        map_payload.offset = 0;
        map_payload.blockSize = 3;
        map_payload.skip = 0;
        map_payload.count = 1;
        map_payload.sourceRowWidth = 3;
        map_payload.mapCells = { 2U, 300U, 0xFFFFU };

        state.paste(0, map_payload);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 3); // clamped to maxTiles() - 1
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 3); // clamped to maxTiles() - 1
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 0);
    }
}

void TestStateAndCommands::testCharsetImageCacheIncrementalInvalidationAndTileTableRevision()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    // 1. Incremental markCharDirty / markBytesDirty / markTileDirty match full renderCharset() pixel-for-pixel.
    {
        State state;
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U);

        CharsetImageCache cache;
        const QImage& initial = cache.sync(state);
        QCOMPARE(cache.lastSyncedCharCount(), 256);
        QCOMPARE(
            initial,
            DocumentImageRenderer::renderCharset(state, false).convertToFormat(QImage::Format_ARGB32_Premultiplied));

        // Mutate physical glyph 3 -> in ECM, banks 0..3 (chars 3, 67, 131, 195) must all update incrementally.
        state.tilePaint(3, QPoint(2, 4), State::PEN_FOREGROUND);
        cache.markCharDirty(3);
        const QImage& after_char = cache.sync(state);
        QCOMPARE(cache.lastSyncedCharCount(), 4);
        QCOMPARE(
            after_char,
            DocumentImageRenderer::renderCharset(state, false).convertToFormat(QImage::Format_ARGB32_Premultiplied));

        // Mutate bytes spanning glyphs 10..11 via markBytesDirty.
        state.tilePaint(10, QPoint(0, 0), State::PEN_FOREGROUND);
        state.tilePaint(11, QPoint(7, 7), State::PEN_FOREGROUND);
        cache.markBytesDirty(10 * 8, 16);
        const QImage& after_bytes = cache.sync(state);
        QCOMPARE(cache.lastSyncedCharCount(), 8); // 2 physical glyphs * 4 ECM banks
        QCOMPARE(
            after_bytes,
            DocumentImageRenderer::renderCharset(state, false).convertToFormat(QImage::Format_ARGB32_Premultiplied));
    }

    // 2. Arbitrary PER_TILE tileTableRevision change invalidates cache when char-to-tile ownership shifts.
    {
        State state;
        state.resetCharsetBuffer();
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 }));
        state.setTileColorDirect(0, 2U);
        state.setTileColorDirect(1, 5U);
        state.setTileCharIndex(0, 0, 0, 4, false);
        state.setTileCharIndex(1, 0, 0, 5, false);
        state.tilePaint(0, QPoint(1, 1), State::PEN_FOREGROUND);
        state.tilePaint(1, QPoint(1, 1), State::PEN_FOREGROUND);

        CharsetImageCache cache;
        const QImage& before_remap = cache.sync(state);
        QCOMPARE(
            before_remap,
            DocumentImageRenderer::renderCharset(state, false).convertToFormat(QImage::Format_ARGB32_Premultiplied));

        // Reassign tile 0 to char 5 (now char 5's first owning tile becomes tile 0 with color 2!).
        state.setTileCharIndex(0, 0, 0, 5, false);
        // Without calling markAllDirty(), sync() detects tileTableRevision() change automatically.
        const QImage& after_remap = cache.sync(state);
        QCOMPARE(cache.lastSyncedCharCount(), 256);
        QCOMPARE(
            after_remap,
            DocumentImageRenderer::renderCharset(state, false).convertToFormat(QImage::Format_ARGB32_Premultiplied));
    }

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testGridSelectionDragShiftAndEdgeClamping()
{
    vchar64::GridSelection selection;
    QVERIFY(!selection.active);
    QCOMPARE(selection.normalizedRect(QPoint(3, 2)), QRect(3, 2, 1, 1));

    // Dragging up-left from cursor (5, 3) to target (2, 1) activates signed span and normalizes to (2, 1, 4x3).
    selection.dragTo(QPoint(5, 3), QPoint(2, 1), 16, 16);
    QVERIFY(selection.active);
    QCOMPARE(selection.size, QSize(-3, -2));
    QCOMPARE(selection.normalizedRect(QPoint(5, 3)), QRect(2, 1, 4, 3));

    // Shift+Left at column 0 MUST NOT collapse to 0 width (stays 1x1 at cursor (0, 0)).
    selection.clear();
    selection.stepWithShift(QPoint(0, 0), QPoint(-1, 0), 16, 16);
    QVERIFY(selection.active);
    QCOMPARE(selection.size, QSize(1, 1));
    QCOMPARE(selection.normalizedRect(QPoint(0, 0)), QRect(0, 0, 1, 1));

    // Shift+Up at row 0 MUST NOT collapse to 0 height (stays 1x1 at cursor (0, 0)).
    selection.clear();
    selection.stepWithShift(QPoint(0, 0), QPoint(0, -1), 16, 16);
    QVERIFY(selection.active);
    QCOMPARE(selection.size, QSize(1, 1));
    QCOMPARE(selection.normalizedRect(QPoint(0, 0)), QRect(0, 0, 1, 1));

    // Shift+Left from column 1 extends leftward to cover [0..1] (width 2).
    selection.clear();
    selection.stepWithShift(QPoint(1, 0), QPoint(-1, 0), 16, 16);
    QVERIFY(selection.active);
    QCOMPARE(selection.size, QSize(-1, 1));
    QCOMPARE(selection.normalizedRect(QPoint(1, 0)), QRect(0, 0, 2, 1));

    // Clamping to a smaller grid bounds an extended selection without collapsing to 0.
    selection.dragTo(QPoint(4, 3), QPoint(15, 12), 16, 16);
    selection.clampToGrid(QPoint(4, 3), 8, 6);
    QCOMPARE(selection.size, QSize(4, 3));
    QCOMPARE(selection.normalizedRect(QPoint(4, 3)), QRect(4, 3, 4, 3));
}

void TestStateAndCommands::testSetColorCommandPinsDefaultTileIndexForUndoRedo()
{
    // 1. PER_TILE mode: default tile_index (-1) must pin the tile active at push time.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setTileColorDirect(3, 2U);
        state.setTileColorDirect(5, 6U);
        state.clearUndoStack();

        state.setTileIndex(3);
        state.setColorForPen(State::PEN_FOREGROUND, 7); // default tile_index == -1
        QCOMPARE(state.tileColors()[3], uint8_t { 7U });
        QCOMPARE(state.tileColors()[5], uint8_t { 6U });

        state.setTileIndex(5);
        state.getUndoStack()->undo();
        QCOMPARE(state.tileColors()[3], uint8_t { 2U });
        QCOMPARE(state.tileColors()[5], uint8_t { 6U });

        state.getUndoStack()->redo();
        QCOMPARE(state.tileColors()[3], uint8_t { 7U });
        QCOMPARE(state.tileColors()[5], uint8_t { 6U });
    }

    // 2. Bitmap PER_TILE mode: screen-color pen with default tile_index (-1) pins active tile.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setTileScreenColorDirect(1, 0x24U);
        state.setTileScreenColorDirect(4, 0x9AU);
        state.clearUndoStack();

        state.setTileIndex(1);
        state.setColorForPen(State::PEN_MULTICOLOR1, 13); // upper nibble of _tileScreenColors[1]
        QCOMPARE(state.tileScreenColors()[1], uint8_t { 0xD4U });
        QCOMPARE(state.tileScreenColors()[4], uint8_t { 0x9AU });

        state.setTileIndex(4);
        state.getUndoStack()->undo();
        QCOMPARE(state.tileScreenColors()[1], uint8_t { 0x24U });
        QCOMPARE(state.tileScreenColors()[4], uint8_t { 0x9AU });

        state.getUndoStack()->redo();
        QCOMPARE(state.tileScreenColors()[1], uint8_t { 0xD4U });
        QCOMPARE(state.tileScreenColors()[4], uint8_t { 0x9AU });
    }
}

void TestStateAndCommands::testCanRotateTileRejectsPartialFormulaicTiles()
{
    State state;
    // 2x2 interleaved=128 in 256-char mode: sub-cells (0, 1) and (1, 1) are out of range (-1).
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 128, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.getTileCharIndex(0, 0, 1), -1);
    QVERIFY(!state.canRotateTile(0));

    // 17x17 interleaved=1 in 256-char mode: 289 sub-cells exceed 256 -> trailing sub-cells are -1.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(17, 17), 1, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.getTileCharIndex(0, 16, 16), -1);
    QVERIFY(!state.canRotateTile(0));

    // Complete 2x2 interleaved=1 tile is still rotatable.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
    QVERIFY(state.canRotateTile(0));
}

void TestStateAndCommands::testGetTileIndexFromCharIndexClampsFormulaicOverflow()
{
    State state;

    // 3x3 interleaved=1: maxTiles() == 256 / 9 == 28, valid tile indices are 0..27.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(3, 3), 1, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.maxTiles(), 28);
    for (int char_index = 252; char_index < 256; ++char_index) {
        const int tile_index = state.getTileIndexFromCharIndex(char_index);
        QVERIFY2(tile_index >= 0 && tile_index < state.maxTiles(), "Trailing char must clamp within maxTiles()");
        QCOMPARE(tile_index, 27);
    }

    // 2x2 interleaved=128: maxTiles() == 64, valid tile indices are 0..63.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 128, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.maxTiles(), 64);
    const int interleaved_tile = state.getTileIndexFromCharIndex(100);
    QVERIFY(interleaved_tile >= 0 && interleaved_tile < state.maxTiles());
    QCOMPARE(interleaved_tile, 63);
}

void TestStateAndCommands::testCopyStateClearsUndoStack()
{
    State source;
    source.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
    source.clearUndoStack();

    State dest;
    dest.tilePaint(1, QPoint(1, 1), State::PEN_FOREGROUND, false);
    QVERIFY(dest.getUndoStack()->count() > 0);
    QVERIFY(dest.isModified());

    dest.copyState(source);
    QCOMPARE(dest.getUndoStack()->count(), 0);
    QVERIFY(!dest.isModified());
}

void TestStateAndCommands::testTileAtlasCacheSyncsOverlappingFormulaicInterleaves()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.resetCharsetBuffer();
    // 2x2 interleaved=2 in 256-char mode: tile 0 references chars {0, 2, 4, 6}
    // and tile 2 references chars {2, 4, 6, 8}, sharing chars 2, 4, and 6.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 2, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 2);
    QCOMPARE(state.getTileCharIndex(2, 0, 0), 2);

    TileAtlasCache cache;
    cache.sync(state);

    // Paint pixel (8, 0) in tile 0 (sub-cell (1, 0) == char 2), which is also tile 2's (0, 0).
    state.tilePaint(0, QPoint(8, 0), State::PEN_FOREGROUND, false);
    cache.markTileDirty(0);
    cache.sync(state);

    const QRect rect_tile2 = cache.sourceRectForTile(2);
    const QColor expected_foreground = Palette::getColor(state.getGlobalColorForPen(State::PEN_FOREGROUND));
    QCOMPARE(cache.atlasImage().pixelColor(rect_tile2.x(), rect_tile2.y()), expected_foreground);

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testSetForegroundColorModeNoOpLeavesUndoClean()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.clearUndoStack();
    QCOMPARE(state.getUndoStack()->count(), 0);
    QVERIFY(!state.isModified());

    state.setForegroundColorMode(State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(state.getUndoStack()->count(), 0);
    QVERIFY(!state.isModified());

    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    QCOMPARE(state.getUndoStack()->count(), 1);
    QVERIFY(state.isModified());
}

void TestStateAndCommands::testModifyMapRowColSliceUndoRedoMultiMapBitmap()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    State::MapBuffer map0(6U, 0U);
    State::MapBuffer map1(6U, 0U);
    State::ColorMapBuffer color0(6U, 0U);
    State::ColorMapBuffer color1(6U, 0U);
    State::ScreenColorMapBuffer screen0(6U, 0U);
    State::ScreenColorMapBuffer screen1(6U, 0U);
    for (size_t i = 0U; i < 6U; ++i) {
        map0[i] = static_cast<uint16_t>(10U + i);
        map1[i] = static_cast<uint16_t>(20U + i);
        color0[i] = static_cast<uint8_t>((i + 1U) & 0x0FU);
        color1[i] = static_cast<uint8_t>((i + 8U) & 0x0FU);
        screen0[i] = static_cast<uint8_t>(0x10U + i);
        screen1[i] = static_cast<uint8_t>(0xA0U + i);
    }

    QVERIFY(state.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(32),
        State::makeDefaultTileColorsBuffer(32),
        QSize(3, 2),
        { map0, map1 },
        { color0, color1 },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 32 },
        std::vector<uint16_t> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
            16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::makeDefaultTileScreenColorsBuffer(32),
        { screen0, screen1 }));
    state.clearUndoStack();

    // InsertRow -> Undo -> Redo -> Undo preserves exact multi-map planes.
    state.mapInsertRow(1);
    QCOMPARE(state.getMapSize(), QSize(3, 3));
    state.undo();
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    QCOMPARE(state.maps()[0], map0);
    QCOMPARE(state.maps()[1], map1);
    QCOMPARE(state.colorMaps()[0], color0);
    QCOMPARE(state.colorMaps()[1], color1);
    QCOMPARE(state.screenColorMaps()[0], screen0);
    QCOMPARE(state.screenColorMaps()[1], screen1);

    // DeleteRow -> Undo restores deleted row slice across all 3 planes and all maps.
    state.mapDeleteRow(1);
    QCOMPARE(state.getMapSize(), QSize(3, 1));
    state.undo();
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    QCOMPARE(state.maps()[0], map0);
    QCOMPARE(state.maps()[1], map1);
    QCOMPARE(state.colorMaps()[0], color0);
    QCOMPARE(state.colorMaps()[1], color1);
    QCOMPARE(state.screenColorMaps()[0], screen0);
    QCOMPARE(state.screenColorMaps()[1], screen1);

    // InsertColumn -> Undo -> DeleteColumn -> Undo preserves every column slice.
    state.mapInsertColumn(1);
    QCOMPARE(state.getMapSize(), QSize(4, 2));
    state.undo();
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    QCOMPARE(state.maps()[0], map0);
    QCOMPARE(state.screenColorMaps()[1], screen1);

    state.mapDeleteColumn(1);
    QCOMPARE(state.getMapSize(), QSize(2, 2));
    state.undo();
    QCOMPARE(state.getMapSize(), QSize(3, 2));
    QCOMPARE(state.maps()[0], map0);
    QCOMPARE(state.maps()[1], map1);
    QCOMPARE(state.colorMaps()[0], color0);
    QCOMPARE(state.colorMaps()[1], color1);
    QCOMPARE(state.screenColorMaps()[0], screen0);
    QCOMPARE(state.screenColorMaps()[1], screen1);
}

void TestStateAndCommands::testPaletteGetColorForPenModesOpenFileDispatchAndSignalBatching()
{
    // 1. Palette::getColorForPen across Hi-Res, Text Multicolor (& 0x07), PER_CHAR_DEF, and Bitmap Multicolor (unmasked).
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setTileIndex(0);
        state.setTileColorDirect(0, 11U); // bit 3 set (11 = 8 + 3)

        // Hi-Res uses full 4-bit color (11).
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_FOREGROUND), Palette::getColor(11));

        // Text Multicolor masks PEN_FOREGROUND to 3 bits (11 & 7 == 3), leaves PEN_BACKGROUND unmasked.
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 14U);
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_FOREGROUND), Palette::getColor(3));
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_BACKGROUND), Palette::getColor(14));

        // PER_CHAR_DEF resolves from _charColors[charIndex] and masks & 7 only when bit 3 is set in Multicolor.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setCharIndex(2);
        state.setCharColorDirect(2, 13U); // 13 & 7 == 5
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_FOREGROUND), Palette::getColor(5));
        state.setCharColorDirect(2, 6U); // Hi-Res char (< 8) stays 6
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_FOREGROUND), Palette::getColor(6));

        // Bitmap Multicolor uses full unmasked 4-bit colors (0..15) for PEN_FOREGROUND.
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setCharColorDirect(2, 13U);
        QCOMPARE(Palette::getColorForPen(&state, State::PEN_FOREGROUND), Palette::getColor(13));
    }

    // 2. State::openFile() dispatch for .fnt (Atari8) followed by .raw/.prg (resets to C64),
    //    and State::export_() invalid format returning InvalidExportFormat.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());

        const QString fnt_path = temp_dir.filePath(QStringLiteral("atari.fnt"));
        {
            QFile file(fnt_path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(QByteArray(1024, '\x11')), static_cast<qint64>(1024));
        }
        const QString raw_path = temp_dir.filePath(QStringLiteral("c64.raw"));
        {
            QFile file(raw_path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(QByteArray(256, '\x22')), static_cast<qint64>(256));
        }
        const QString prg_path = temp_dir.filePath(QStringLiteral("c64.prg"));
        {
            QFile file(prg_path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QByteArray prg_bytes;
            prg_bytes.append('\x00');
            prg_bytes.append('\x38');
            prg_bytes.append(16, '\x33');
            QCOMPARE(file.write(prg_bytes), static_cast<qint64>(prg_bytes.size()));
        }

        State state;
        const vchar64::Result<vchar64::ImportReport> fnt_result = state.openFile(fnt_path);
        QVERIFY2(fnt_result.isOk(), qPrintable(fnt_result.isOk() ? QString() : fnt_result.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x11U));

        // Loading a non-.fnt file into the same State must reset keyboard mapping to C64.
        const vchar64::Result<vchar64::ImportReport> raw_result = state.openFile(raw_path);
        QVERIFY2(raw_result.isOk(), qPrintable(raw_result.isOk() ? QString() : raw_result.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x22U));

        const vchar64::Result<vchar64::ImportReport> prg_result = state.openFile(prg_path);
        QVERIFY2(prg_result.isOk(), qPrintable(prg_result.isOk() ? QString() : prg_result.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x33U));

        State::ExportProperties export_properties = state.exportProperties();
        export_properties.format = static_cast<State::ExportFormat>(99);
        state.setExportedFilenameDirect(temp_dir.filePath(QStringLiteral("out.bin")));
        state.setExportPropertiesDirect(export_properties);
        const vchar64::Result<void> export_result = state.export_();
        QVERIFY(!export_result.isOk());
        QCOMPARE(export_result.error().code, vchar64::ErrorCode::InvalidExportFormat);
    }

    // 3. Signal batching: ClearMapCommand::undo() emits mapContentUpdated once;
    //    SetTileCharCommand undo/redo bumps tileTableRevision once per command even after coalescing.
    {
        State state;
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(4),
            QSize(4, 3),
            { State::MapBuffer(12U, 1U) },
            { State::ColorMapBuffer(12U, 5U) },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(4),
            { State::ScreenColorMapBuffer(12U, 0x24U) }));
        state.clearUndoStack();

        state.mapClear(0);
        QSignalSpy map_spy(&state, &State::mapContentUpdated);
        state.undo();
        QCOMPARE(map_spy.count(), 1);
        QCOMPARE(state.map()[0], static_cast<uint16_t>(1U));
        QCOMPARE(state.colorMap()[0], static_cast<uint8_t>(5U));
        QCOMPARE(state.screenColorMapAt(0)->at(0), static_cast<uint8_t>(0x24U));

        // Coalesce 4 sub-cell edits into a single SetTileCharCommand, then verify undo & redo emit 1 revision bump each.
        state.setTileCharIndex(0, 0, 0, 20, false);
        state.setTileCharIndex(0, 1, 0, 21, true);
        state.setTileCharIndex(0, 0, 1, 22, true);
        state.setTileCharIndex(0, 1, 1, 23, true);

        QSignalSpy composition_spy(&state, &State::tileCompositionUpdated);
        const uint64_t revision_before_undo = state.tileTableRevision();
        state.undo();
        QCOMPARE(composition_spy.count(), 1);
        QCOMPARE(state.tileTableRevision(), revision_before_undo + 1ULL);
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), 3);

        composition_spy.clear();
        const uint64_t revision_before_redo = state.tileTableRevision();
        state.redo();
        QCOMPARE(composition_spy.count(), 1);
        QCOMPARE(state.tileTableRevision(), revision_before_redo + 1ULL);
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 20);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), 23);
    }
}

void TestStateAndCommands::testReplaceCharsetCommandPreservesMetadataAndUndoRedo()
{
    State state;
    state.setCharMaterialDirect(3, 1U);
    state.setTileTagDirect(5, 42U);
    state.setTileNameDirect(5, QStringLiteral("Brick"));
    state.setTileColorDirect(7, 14U);

    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("Grass");
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Turf"), QColor(0x00, 0xAA, 0x00) });
    terrain.tileMasks[2U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
    state.setTerrainSetsDirect({ terrain });

    QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 9U })));
    state.clearUndoStack();

    const State::CharsetBuffer original_charset = state.charset();
    const std::vector<uint8_t> expected_materials = state.charMaterials();
    const std::vector<uint8_t> expected_tags = state.tileTags();
    const std::vector<QString> expected_names = state.tileNames();
    const std::vector<vchar64::TerrainSet> expected_terrains = state.terrainSets();
    const State::TileColorsBuffer expected_tile_colors = state.tileColors();
    const std::vector<State::MapBuffer> expected_maps = state.maps();

    QSignalSpy spy_charset(&state, &State::charsetUpdated);
    QSignalSpy spy_contents(&state, &State::contentsChanged);
    QVERIFY(spy_charset.isValid());
    QVERIFY(spy_contents.isValid());

    // No-op equality and mismatched-size guards must push 0 undo entries and emit 0 signals.
    state.replaceCharset(original_charset);
    state.replaceCharset(State::CharsetBuffer(512U, 0xAAU));
    state.replaceCharset(State::CharsetBuffer(8000U, 0xAAU));
    QCOMPARE(state.undoStack()->count(), 0);
    QCOMPARE(spy_charset.count(), 0);
    QCOMPARE(spy_contents.count(), 0);
    QCOMPARE(state.charset(), original_charset);

    // Valid replacement updates only _charset while preserving all metadata and maps.
    const State::CharsetBuffer replacement(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0x5AU);
    state.replaceCharset(replacement);
    QCOMPARE(spy_charset.count(), 1);
    QCOMPARE(spy_contents.count(), 1);
    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(state.charset(), replacement);
    QCOMPARE(state.charMaterials(), expected_materials);
    QCOMPARE(state.tileTags(), expected_tags);
    QCOMPARE(state.tileNames(), expected_names);
    QCOMPARE(state.terrainSets(), expected_terrains);
    QCOMPARE(state.tileColors(), expected_tile_colors);
    QCOMPARE(state.maps(), expected_maps);

    state.undo();
    QCOMPARE(state.charset(), original_charset);
    QVERIFY(state.undoStack()->isClean());
    QCOMPARE(spy_charset.count(), 2);

    state.redo();
    QCOMPARE(state.charset(), replacement);
    QCOMPARE(spy_charset.count(), 3);
}

void TestStateAndCommands::testHeterogeneousMapInsertDeleteSwitchAndRender()
{
    // 1. Heterogeneous State::canAddMap(const QSize&) capacity accounting (scoped to release
    //    ~67M-cell buffers immediately before subsequent ASan tests).
    {
        constexpr size_t kBigCells = 4096U * 4096U;
        constexpr size_t kAlmostBigCells = 4096U * 4095U;
        State big_state;
        std::vector<QSize> big_sizes {
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4095),
        };
        std::vector<State::MapBuffer> big_maps;
        big_maps.emplace_back(kBigCells, uint16_t { 0U });
        big_maps.emplace_back(kBigCells, uint16_t { 0U });
        big_maps.emplace_back(kBigCells, uint16_t { 0U });
        big_maps.emplace_back(kAlmostBigCells, uint16_t { 0U });
        QVERIFY(big_state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(),
            State::makeDefaultTileColorsBuffer(),
            std::move(big_sizes),
            std::move(big_maps),
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_HIRES));
        QVERIFY(big_state.canAddMap(QSize(40, 25)));
        QVERIFY(!big_state.canAddMap(QSize(4096, 4096)));
        QVERIFY(!big_state.canAddMap());
        QVERIFY(!big_state.canAddMap(QSize(0, 10)));
        QVERIFY(!big_state.canAddMap(QSize(-5, 10)));
    }
    {
        State full_maps_state;
        std::vector<State::MapBuffer> max_maps(static_cast<size_t>(State::kMaxMaps), State::MapBuffer(1U, 0U));
        QVERIFY(full_maps_state.replaceMaps(QSize(1, 1), std::move(max_maps)));
        QVERIFY(!full_maps_state.canAddMap(QSize(1, 1)));
    }

    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    // 2. State::addImportedMap(...) heterogeneous insert + signal emissions.
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0xFFU }); // Tile 1: solid foreground
    state.setCharsetBytes(charset.data(), charset.size());
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 1U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 1U);

    State::MapBuffer map0_cells(40U * 200U, uint16_t { 0U });
    map0_cells[199U * 40U + 39U] = 1U;
    QVERIFY(state.replaceMap(QSize(40, 200), std::move(map0_cells)));

    State::MapColorOverride map0_override;
    map0_override.enabled = true;
    map0_override.penColors = { 2U, 3U, 4U, 5U, 6U };
    state.setMapColorOverrideDirect(0, map0_override);

    vchar64::MapEntityLayer map0_entities;
    map0_entities.entities.push_back(vchar64::MapEntity { 1U, 2U, 0U, { } });
    map0_entities.zones.push_back(vchar64::MapTriggerZone { 0U, 0U, 4U, 4U, 1U, QStringLiteral("Start") });
    state.setEntityDataDirect({ }, { map0_entities });
    state.clearUndoStack();

    QSignalSpy spy_index(&state, &State::mapIndexUpdated);
    QSignalSpy spy_size(&state, &State::mapSizeUpdated);
    QSignalSpy spy_names(&state, &State::mapNamesUpdated);
    QSignalSpy spy_colors(&state, &State::colorPropertiesUpdated);
    QSignalSpy spy_content(&state, &State::mapContentUpdated);

    State::MapBuffer vice_map_cells(40U * 25U, uint16_t { 0U });
    vice_map_cells[0] = 1U;
    State::ColorMapBuffer vice_color_cells(40U * 25U, uint8_t { 7U });
    state.addImportedMap(
        QSize(40, 25),
        vice_map_cells,
        vice_color_cells,
        { },
        QStringLiteral("VICE Screen"));

    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getMapSize(), QSize(40, 25));
    QCOMPARE(state.getMapSize(0), QSize(40, 200));
    QCOMPARE(state.getMapSize(1), QSize(40, 25));
    QCOMPARE(state.getMapName(1), QStringLiteral("VICE Screen"));
    QVERIFY(!state.hasUniformMapSizes());
    QCOMPARE(spy_index.count(), 1);
    QCOMPARE(spy_size.count(), 1);
    QCOMPARE(spy_names.count(), 1);
    QVERIFY(spy_colors.count() >= 1);
    QCOMPARE(spy_content.count(), 1);

    // 3. Landmine #2: public State::setMapIndex syncs _mapSize & emits mapSizeUpdated + colorPropertiesUpdated.
    spy_index.clear();
    spy_size.clear();
    spy_colors.clear();
    spy_content.clear();
    state.setMapIndex(0);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getMapSize(), QSize(40, 200));
    QCOMPARE(spy_size.count(), 1);
    QVERIFY(spy_colors.count() >= 1);
    QCOMPARE(spy_content.count(), 1);
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 2);

    state.mapPaint(QPoint(39, 199), 2, false);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(39, 199)), 2);
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(39, 199)), 1);

    spy_size.clear();
    spy_colors.clear();
    state.setMapIndex(1);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getMapSize(), QSize(40, 25));
    QCOMPARE(spy_size.count(), 1);
    QVERIFY(spy_colors.count() >= 1);
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);

    // 4. mapDuplicate() captures heterogeneous _initialMapSize across map switches + undo/redo.
    state.mapDuplicate();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapSize(2), QSize(40, 25));
    state.setMapIndex(0);
    QCOMPARE(state.getMapSize(), QSize(40, 200));
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    state.redo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapSize(2), QSize(40, 25));
    state.undo();
    QCOMPARE(state.getMapCount(), 2);

    // 5. DeleteMapCommand heterogeneous lossless undo (size + color override + entity layer + signals).
    state.setMapIndex(1);
    State::MapColorOverride map1_override;
    map1_override.enabled = true;
    map1_override.penColors = { 9U, 8U, 7U, 6U, 5U };
    state.setMapColorOverrideDirect(1, map1_override);

    vchar64::MapEntityLayer map1_entities;
    map1_entities.entities.push_back(vchar64::MapEntity { 10U, 5U, 0U, { } });
    map1_entities.zones.push_back(vchar64::MapTriggerZone { 1U, 1U, 3U, 3U, 2U, QStringLiteral("Boss") });
    state.setMapEntityLayer(1, map1_entities);

    spy_size.clear();
    spy_colors.clear();
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 1);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getMapSize(), QSize(40, 200));
    QCOMPARE(spy_size.count(), 1);
    QVERIFY(spy_colors.count() >= 1);

    spy_size.clear();
    spy_colors.clear();
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getMapSize(), QSize(40, 25));
    QCOMPARE(state.getMapName(1), QStringLiteral("VICE Screen"));
    QCOMPARE(state.mapColorOverride(1).enabled, true);
    QCOMPARE(state.mapColorOverride(1).penColors[0], static_cast<uint8_t>(9U));
    QCOMPARE(state.entityLayer(1).entities.size(), static_cast<size_t>(1U));
    QCOMPARE(state.entityLayer(1).zones.size(), static_cast<size_t>(1U));
    QCOMPARE(spy_size.count(), 1);
    QVERIFY(spy_colors.count() >= 1);

    state.redo();
    QCOMPARE(state.getMapCount(), 1);
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getMapSize(), QSize(40, 25));
    QCOMPARE(state.getMapName(1), QStringLiteral("VICE Screen"));
    QCOMPARE(state.mapColorOverride(1).penColors[0], static_cast<uint8_t>(9U));
    QCOMPARE(state.entityLayer(1).entities.size(), static_cast<size_t>(1U));
    QCOMPARE(state.entityLayer(1).zones.size(), static_cast<size_t>(1U));

    // 6. Landmine #3: DocumentImageRenderer::renderMap & exportPNG across heterogeneous maps.
    state.setMapIndex(0);
    const QImage image1 = DocumentImageRenderer::renderMap(state, 1, false);
    QCOMPARE(image1.size(), QSize(320, 200));
    // Map 1 has override FG=6 (solid tile 1 at (0,0)) and BG=9 (blank tile 0 at (1,0)).
    QCOMPARE(QColor::fromRgba(image1.pixel(0, 0)), Palette::getColor(6));
    QCOMPARE(QColor::fromRgba(image1.pixel(8, 0)), Palette::getColor(9));

    state.setMapIndex(1);
    const QImage image0 = DocumentImageRenderer::renderMap(state, 0, false);
    QCOMPARE(image0.size(), QSize(320, 1600));
    // Map 0 has override FG=5 (solid tile 1 at (39,199)) and BG=2 (blank tile 0 at (0,0)).
    QCOMPARE(QColor::fromRgba(image0.pixel(39 * 8, 199 * 8)), Palette::getColor(5));
    QCOMPARE(QColor::fromRgba(image0.pixel(0, 0)), Palette::getColor(2));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString base_png = temp_dir.filePath(QStringLiteral("het.png"));
    const vchar64::Result<void> png_result = state.exportPNG(base_png, false, true, false, true);
    QVERIFY2(png_result.isOk(), qPrintable(png_result.isOk() ? QString() : png_result.errorMessage()));

    const QImage exported_map1(temp_dir.filePath(QStringLiteral("het-map01.png")));
    const QImage exported_map2(temp_dir.filePath(QStringLiteral("het-map02.png")));
    QVERIFY(!exported_map1.isNull());
    QVERIFY(!exported_map2.isNull());
    QCOMPARE(exported_map1.size(), QSize(320, 1600));
    QCOMPARE(exported_map2.size(), QSize(320, 200));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testDirectTileTableAndActiveMapMutators()
{
    // A. State::setTileTableDirect()
    {
        State state;
        state.setTileColorDirect(0, 2U);
        state.setTileColorDirect(1, 5U);
        state.setTileScreenColorDirect(0, 0x24U);
        state.setTileTagDirect(10, 77U);
        state.setTileNameDirect(10, QStringLiteral("TrimmedTile"));
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.pairs.push_back(vchar64::KerningPair { 0U, 1U, -1 });
        kerning.pairs.push_back(vchar64::KerningPair { 0U, 10U, -2 });
        state.setFontKerningDirect(kerning);
        state.setTileIndex(20);
        state.setCharIndex(20);
        state.clearUndoStack();

        QSignalSpy spy_contents(&state, &State::contentsChanged);
        QSignalSpy spy_tile_properties(&state, &State::tilePropertiesUpdated);
        QSignalSpy spy_tile_composition(&state, &State::tileCompositionUpdated);
        QSignalSpy spy_map_size(&state, &State::mapSizeUpdated);
        QSignalSpy spy_map_content(&state, &State::mapContentUpdated);

        const uint64_t revision_before = state.tileTableRevision();
        const State::TileProperties valid_arbitrary {
            QSize(2, 2),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            4
        };
        const std::vector<uint16_t> valid_table {
            0U, 1U, 2U, 3U,
            4U, 5U, 6U, 7U,
            8U, 9U, 10U, 11U,
            12U, 13U, 14U, 255U
        };
        QVERIFY(state.setTileTableDirect(valid_arbitrary, valid_table));
        QCOMPARE(state.getTileProperties(), valid_arbitrary);
        QCOMPARE(state.tileTable(), valid_table);
        QCOMPARE(state.tileTableRevision(), revision_before + 1ULL);
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(2U));
        QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(5U));
        QCOMPARE(state.tileScreenColors()[0], static_cast<uint8_t>(0x24U));
        // Tile 10 exceeded new limit (4), so lazy tag/name tables cleared and kerning normalized.
        QVERIFY(state.tileTags().empty());
        QVERIFY(state.tileNames().empty());
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(4U));
        QCOMPARE(state.fontKerning().pairs.size(), static_cast<size_t>(1U));
        QCOMPARE(state.getTileIndex(), 3);
        QVERIFY(state.getCharIndex() >= 0 && state.getCharIndex() < state.activeCharCount());
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(spy_contents.count(), 0);
        QCOMPARE(spy_tile_properties.count(), 0);
        QCOMPARE(spy_tile_composition.count(), 0);
        QCOMPARE(spy_map_size.count(), 0);
        QCOMPARE(spy_map_content.count(), 0);

        // Atomic failures: zero mutation and unchanged revision.
        const State::TileProperties saved_properties = state.getTileProperties();
        const std::vector<uint16_t> saved_table = state.tileTable();
        const State::TileColorsBuffer saved_colors = state.tileColors();
        const State::TileScreenColorsBuffer saved_screen_colors = state.tileScreenColors();
        const uint64_t saved_revision = state.tileTableRevision();

        auto assert_invalid_table = [&](const State::TileProperties& bad_properties, const std::vector<uint16_t>& bad_table) {
            QVERIFY(!state.setTileTableDirect(bad_properties, bad_table));
            QCOMPARE(state.getTileProperties(), saved_properties);
            QCOMPARE(state.tileTable(), saved_table);
            QCOMPARE(state.tileColors(), saved_colors);
            QCOMPARE(state.tileScreenColors(), saved_screen_colors);
            QCOMPARE(state.tileTableRevision(), saved_revision);
            QCOMPARE(state.undoStack()->count(), 0);
        };

        assert_invalid_table(State::TileProperties { QSize(0, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }, { });
        assert_invalid_table(State::TileProperties { QSize(1, 0), 1, State::TILE_LAYOUT_FORMULA, 0 }, { });
        assert_invalid_table(State::TileProperties { QSize(33, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }, { });
        assert_invalid_table(State::TileProperties { QSize(2, 2), 2, State::TILE_LAYOUT_ARBITRARY, 4 }, valid_table);
        assert_invalid_table(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 0 }, { });
        assert_invalid_table(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles + 1 },
            std::vector<uint16_t>(static_cast<size_t>(State::kMaxArbitraryTiles + 1), 0U));
        // Off-by-one short & off-by-one long table.
        assert_invalid_table(valid_arbitrary, std::vector<uint16_t>(15U, 0U));
        assert_invalid_table(valid_arbitrary, std::vector<uint16_t>(17U, 0U));
        // Entry >= activeCharCount() (256 in Text mode).
        std::vector<uint16_t> out_of_bounds_table = valid_table;
        out_of_bounds_table[7] = 256U;
        assert_invalid_table(valid_arbitrary, out_of_bounds_table);

        // Formulaic layout unconditionally clears passed non-empty tileTable and increments revision.
        const State::TileProperties formula_properties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(state.setTileTableDirect(formula_properties, std::vector<uint16_t> { 1U, 2U, 3U }));
        QCOMPARE(state.getTileProperties(), formula_properties);
        QVERIFY(state.tileTable().empty());
        QCOMPARE(state.tileTableRevision(), saved_revision + 1ULL);
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(spy_contents.count(), 0);
        QCOMPARE(spy_tile_properties.count(), 0);
    }

    // Bitmap ceiling in setTileTableDirect: 4096 valid, 4097 invalid, entry >= activeCharCount() invalid.
    {
        State bitmap_state;
        QVERIFY(bitmap_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(1000),
            QSize(40, 25),
            std::vector<State::MapBuffer> { State::MapBuffer(1000U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(1000U, 0x05U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1000 },
            std::vector<uint16_t>(1000U, 0U),
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(1000),
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(1000U, 0x10U) }));
        bitmap_state.clearUndoStack();

        const State::TileProperties max_bitmap_properties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            State::kMaxBitmapTiles
        };
        std::vector<uint16_t> max_bitmap_table(static_cast<size_t>(State::kMaxBitmapTiles), 999U);
        QVERIFY(bitmap_state.setTileTableDirect(max_bitmap_properties, max_bitmap_table));
        QCOMPARE(bitmap_state.maxTiles(), State::kMaxBitmapTiles);

        // Entry 1000 == activeCharCount() (1000) must fail atomically.
        std::vector<uint16_t> bad_bitmap_entry = max_bitmap_table;
        bad_bitmap_entry[0] = 1000U;
        QVERIFY(!bitmap_state.setTileTableDirect(max_bitmap_properties, bad_bitmap_entry));

        // 4097 tiles exceeds kMaxBitmapTiles (4096) and must fail.
        const State::TileProperties over_bitmap_properties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            State::kMaxBitmapTiles + 1
        };
        QVERIFY(!bitmap_state.setTileTableDirect(
            over_bitmap_properties,
            std::vector<uint16_t>(static_cast<size_t>(State::kMaxBitmapTiles + 1), 0U)));
        QCOMPARE(bitmap_state.undoStack()->count(), 0);
    }

    // B. State::replaceActiveMapDirect()
    {
        State state;
        // Build 2 heterogeneous maps: map 0 (20x15) and map 1 (24x18).
        std::vector<QSize> initial_sizes { QSize(20, 15), QSize(24, 18) };
        std::vector<State::MapBuffer> initial_maps {
            State::MapBuffer(20U * 15U, 3U),
            State::MapBuffer(24U * 18U, 7U)
        };
        std::vector<State::ColorMapBuffer> initial_colors {
            State::ColorMapBuffer(20U * 15U, 0x04U),
            State::ColorMapBuffer(24U * 18U, 0x06U)
        };
        QVERIFY(state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            initial_sizes,
            initial_maps,
            initial_colors,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_HIRES));

        // Seed entity types, 2 entities at (2, 2) and (19, 14), and 2 trigger zones
        // (one in-bounds spanning past 10x10 and one fully out-of-bounds) on map 1.
        vchar64::EntityType hero_type;
        hero_type.typeId = 0U;
        hero_type.name = QStringLiteral("Hero");
        vchar64::MapEntityLayer map1_layer;
        map1_layer.entities.push_back(vchar64::MapEntity { 2U, 2U, 0U, { } });
        map1_layer.entities.push_back(vchar64::MapEntity { 19U, 14U, 0U, { } });
        map1_layer.zones.push_back(vchar64::MapTriggerZone { 5U, 5U, 12U, 10U, 1U, QStringLiteral("BossRoom") });
        map1_layer.zones.push_back(vchar64::MapTriggerZone { 15U, 12U, 2U, 2U, 2U, QStringLiteral("OutZone") });
        state.setEntityDataDirect(
            std::vector<vchar64::EntityType> { hero_type },
            std::vector<vchar64::MapEntityLayer> { vchar64::MapEntityLayer { }, map1_layer });
        state.setMapIndex(1);
        state.clearUndoStack();

        QSignalSpy spy_contents(&state, &State::contentsChanged);
        QSignalSpy spy_map_size(&state, &State::mapSizeUpdated);
        QSignalSpy spy_map_content(&state, &State::mapContentUpdated);
        QSignalSpy spy_entities(&state, &State::entityLayerUpdated);

        // Shrink active map (index 1) to 10x10 with unmasked 0xFF color bytes.
        State::MapBuffer new_map(100U, 12U);
        new_map[0] = 42U;
        State::ColorMapBuffer unmasked_colors(100U, 0xFFU);
        unmasked_colors[0] = 0xF5U;
        QVERIFY(state.replaceActiveMapDirect(QSize(10, 10), new_map, unmasked_colors));

        // Map 0 untouched; Map 1 & getMapSize() updated; color masked; _screenColorMaps empty.
        QCOMPARE(state.getMapSize(0), QSize(20, 15));
        QCOMPARE(state.mapAt(0), initial_maps[0]);
        QCOMPARE(state.colorMapAt(0), initial_colors[0]);
        QCOMPARE(state.getMapSize(1), QSize(10, 10));
        QCOMPARE(state.getMapSize(), QSize(10, 10));
        QCOMPARE(state.mapAt(1)[0], static_cast<uint16_t>(42U));
        QCOMPARE(state.colorMapAt(1)[0], static_cast<uint8_t>(0x05U));
        QCOMPARE(state.colorMapAt(1)[99], static_cast<uint8_t>(0x0FU));
        QVERIFY(!state.hasAnyScreenColorMap());
        QCOMPARE(state.screenColorMapAt(1), nullptr);

        // Critical entity preservation & MapEntityLayer::clampToMapSize() semantics:
        // _entityTypes and in-bounds entities/zones survive (NOT cleared like replaceMap()),
        // out-of-bounds entries are pruned, and overlapping zones clamp to map bounds.
        QCOMPARE(state.entityTypes().size(), static_cast<size_t>(1U));
        QCOMPARE(state.entityTypes()[0].name, QStringLiteral("Hero"));
        QCOMPARE(state.entityLayer(1).entities.size(), static_cast<size_t>(1U));
        QCOMPARE(state.entityLayer(1).entities[0].x, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(1).entities[0].y, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(1).zones.size(), static_cast<size_t>(1U));
        QCOMPARE(state.entityLayer(1).zones[0].x, static_cast<uint16_t>(5U));
        QCOMPARE(state.entityLayer(1).zones[0].y, static_cast<uint16_t>(5U));
        QCOMPARE(state.entityLayer(1).zones[0].width, static_cast<uint16_t>(5U));
        QCOMPARE(state.entityLayer(1).zones[0].height, static_cast<uint16_t>(5U));

        // Empty colorCells defaults to TILE_COLORS_DEFAULT; in-bounds entity stays and zone re-clamps.
        QVERIFY(state.replaceActiveMapDirect(QSize(8, 6), State::MapBuffer(48U, 9U), { }));
        QCOMPARE(state.getMapSize(1), QSize(8, 6));
        QCOMPARE(state.colorMapAt(1).size(), static_cast<size_t>(48U));
        QCOMPARE(state.colorMapAt(1)[0], State::TILE_COLORS_DEFAULT);
        QCOMPARE(state.entityLayer(1).entities.size(), static_cast<size_t>(1U));
        QCOMPARE(state.entityLayer(1).entities[0].x, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(1).entities[0].y, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(1).zones.size(), static_cast<size_t>(1U));
        QCOMPARE(state.entityLayer(1).zones[0].width, static_cast<uint16_t>(3U));
        QCOMPARE(state.entityLayer(1).zones[0].height, static_cast<uint16_t>(1U));

        // Atomic failure validation: zero mutation on every invalid call.
        const State::MapBuffer saved_map = state.mapAt(1);
        const State::ColorMapBuffer saved_color = state.colorMapAt(1);
        const QSize saved_size = state.getMapSize(1);
        const vchar64::MapEntityLayer saved_layer = state.entityLayer(1);

        QVERIFY(!state.replaceActiveMapDirect(QSize(0, 5), { }, { }));
        QVERIFY(!state.replaceActiveMapDirect(QSize(5, 0), { }, { }));
        QVERIFY(!state.replaceActiveMapDirect(QSize(State::kMaxMapDim + 1, 1), State::MapBuffer(static_cast<size_t>(State::kMaxMapDim + 1), 0U), { }));
        QVERIFY(!state.replaceActiveMapDirect(QSize(4, 4), State::MapBuffer(15U, 0U), { }));
        QVERIFY(!state.replaceActiveMapDirect(QSize(4, 4), State::MapBuffer(16U, 0U), State::ColorMapBuffer(15U, 0U)));
        QVERIFY(!state.replaceActiveMapDirect(
            QSize(4, 4),
            State::MapBuffer(16U, 0U),
            State::ColorMapBuffer(16U, 0U),
            State::ScreenColorMapBuffer(15U, 0U)));

        QCOMPARE(state.getMapSize(1), saved_size);
        QCOMPARE(state.mapAt(1), saved_map);
        QCOMPARE(state.colorMapAt(1), saved_color);
        QCOMPARE(state.entityLayer(1), saved_layer);
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(spy_contents.count(), 0);
        QCOMPARE(spy_map_size.count(), 0);
        QCOMPARE(spy_map_content.count(), 0);
        QCOMPARE(spy_entities.count(), 0);
    }

    // Bitmap mode replaceActiveMapDirect updates _screenColorMaps (explicit & default-fill).
    {
        State bitmap_state;
        QVERIFY(bitmap_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(1000),
            QSize(40, 25),
            std::vector<State::MapBuffer> { State::MapBuffer(1000U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(1000U, 0x05U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1000 },
            std::vector<uint16_t>(1000U, 0U),
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(1000),
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(1000U, 0x10U) }));
        bitmap_state.clearUndoStack();

        State::ScreenColorMapBuffer custom_screen(200U, 0x7AU);
        QVERIFY(bitmap_state.replaceActiveMapDirect(
            QSize(20, 10),
            State::MapBuffer(200U, 1U),
            State::ColorMapBuffer(200U, 0x03U),
            custom_screen));
        QCOMPARE(bitmap_state.getMapSize(), QSize(20, 10));
        QCOMPARE(bitmap_state.screenColorMaps().size(), static_cast<size_t>(1U));
        QCOMPARE(bitmap_state.screenColorMaps()[0][0], static_cast<uint8_t>(0x7AU));

        // Empty screenColorCells defaults to kDefaultScreenColor.
        QVERIFY(bitmap_state.replaceActiveMapDirect(
            QSize(10, 5),
            State::MapBuffer(50U, 2U),
            State::ColorMapBuffer(50U, 0x04U)));
        QCOMPARE(bitmap_state.screenColorMaps()[0].size(), static_cast<size_t>(50U));
        QCOMPARE(bitmap_state.screenColorMaps()[0][0], State::kDefaultScreenColor);
        QCOMPARE(bitmap_state.undoStack()->count(), 0);
    }

    // Total map cells cap (canResizeActiveMapTo == false) rejects atomically.
    {
        State near_cap_state;
        constexpr size_t kFull4096Cells = 4096U * 4096U;
        constexpr size_t kAlmost4096Cells = 4096U * 4095U;
        std::vector<QSize> variable_sizes {
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4095),
            QSize(40, 25),
        };
        std::vector<State::MapBuffer> variable_maps;
        variable_maps.reserve(5U);
        variable_maps.emplace_back(kFull4096Cells, 0U);
        variable_maps.emplace_back(kFull4096Cells, 0U);
        variable_maps.emplace_back(kFull4096Cells, 0U);
        variable_maps.emplace_back(kAlmost4096Cells, 0U);
        variable_maps.emplace_back(1000U, 0U);
        QVERIFY(near_cap_state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            std::move(variable_sizes),
            std::move(variable_maps),
            std::vector<State::ColorMapBuffer> { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_HIRES));
        near_cap_state.setMapIndex(4);
        near_cap_state.clearUndoStack();

        QVERIFY(!near_cap_state.replaceActiveMapDirect(
            QSize(100, 50),
            State::MapBuffer(5000U, 1U),
            State::ColorMapBuffer(5000U, 0x05U)));
        QCOMPARE(near_cap_state.getMapSize(4), QSize(40, 25));
        QCOMPARE(near_cap_state.undoStack()->count(), 0);
    }
}

void TestStateAndCommands::testHeterogeneousMapRowColInsertDeleteUndoAndEntities()
{
    // 1. Heterogeneous multi-map Bitmap Multicolor row/column insert & delete + entities + cross-map undo.
    {
        State state;
        std::vector<QSize> initial_sizes { QSize(4, 3), QSize(6, 5) };
        State::MapBuffer map0(12U, 0U);
        State::ColorMapBuffer color0(12U, 0U);
        State::ScreenColorMapBuffer screen0(12U, 0U);
        for (size_t i = 0U; i < 12U; ++i) {
            map0[i] = static_cast<uint16_t>(10U + i);
            color0[i] = static_cast<uint8_t>((i + 1U) & 0x0FU);
            screen0[i] = static_cast<uint8_t>(0x20U + i);
        }
        State::MapBuffer map1(30U, 0U);
        State::ColorMapBuffer color1(30U, 0U);
        State::ScreenColorMapBuffer screen1(30U, 0U);
        for (size_t i = 0U; i < 30U; ++i) {
            map1[i] = static_cast<uint16_t>(50U + i);
            color1[i] = static_cast<uint8_t>((i + 5U) & 0x0FU);
            screen1[i] = static_cast<uint8_t>(0x80U + i);
        }

        QVERIFY(state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(128),
            State::makeDefaultTileColorsBuffer(128),
            initial_sizes,
            { map0, map1 },
            { color0, color1 },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(128),
            { screen0, screen1 }));

        vchar64::MapEntityLayer layer0;
        layer0.entities.push_back(vchar64::MapEntity { 1U, 0U, 1U, { } });
        layer0.entities.push_back(vchar64::MapEntity { 2U, 1U, 2U, { } });
        layer0.entities.push_back(vchar64::MapEntity { 3U, 2U, 3U, { } });
        layer0.zones.push_back(vchar64::MapTriggerZone { 0U, 0U, 3U, 2U, 1U, QStringLiteral("SpanRow1") });
        layer0.zones.push_back(vchar64::MapTriggerZone { 1U, 2U, 2U, 1U, 2U, QStringLiteral("BottomZone") });

        vchar64::MapEntityLayer layer1;
        layer1.entities.push_back(vchar64::MapEntity { 5U, 4U, 9U, { } });
        layer1.zones.push_back(vchar64::MapTriggerZone { 2U, 3U, 3U, 2U, 4U, QStringLiteral("Map1Zone") });

        state.setEntityDataDirect({ }, { layer0, layer1 });
        state.setMapIndex(0);
        state.clearUndoStack();

        QSignalSpy spy_entities(&state, &State::entityLayerUpdated);

        // InsertRow(1) on heterogeneous Map 0 -> only Map 0 grows to 4x4; Map 1 untouched.
        state.mapInsertRow(1);
        QCOMPARE(state.getMapSize(0), QSize(4, 4));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QCOMPARE(state.mapAt(1), map1);
        QCOMPARE(state.colorMapAt(1), color1);
        QCOMPARE(*state.screenColorMapAt(1), screen1);
        QCOMPARE(state.entityLayer(1), layer1);
        QCOMPARE(state.entityLayer(0).entities[0].y, static_cast<uint16_t>(0U));
        QCOMPARE(state.entityLayer(0).entities[1].y, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(0).entities[2].y, static_cast<uint16_t>(3U));
        QCOMPARE(state.entityLayer(0).zones[0].height, static_cast<uint16_t>(3U));
        QCOMPARE(state.entityLayer(0).zones[1].y, static_cast<uint16_t>(3U));
        QVERIFY(spy_entities.count() >= 1);

        // Cross-map undo from Map 1 restores Map 0's exact buffers and entity layer.
        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(4, 3));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QCOMPARE(state.mapAt(0), map0);
        QCOMPARE(state.colorMapAt(0), color0);
        QCOMPARE(*state.screenColorMapAt(0), screen0);
        QCOMPARE(state.entityLayer(0), layer0);
        QCOMPARE(state.mapAt(1), map1);

        // DeleteRow(1) on Map 0 -> row 1 entity dropped, row 2 shifts to 1, Map 1 untouched.
        state.mapDeleteRow(1);
        QCOMPARE(state.getMapSize(0), QSize(4, 2));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QCOMPARE(state.entityLayer(0).entities.size(), static_cast<size_t>(2U));
        QCOMPARE(state.entityLayer(0).entities[0].y, static_cast<uint16_t>(0U));
        QCOMPARE(state.entityLayer(0).entities[1].y, static_cast<uint16_t>(1U));
        QCOMPARE(state.entityLayer(0).zones[0].height, static_cast<uint16_t>(1U));
        QCOMPARE(state.entityLayer(0).zones[1].y, static_cast<uint16_t>(1U));
        QCOMPARE(state.mapAt(1), map1);

        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(4, 3));
        QCOMPARE(state.mapAt(0), map0);
        QCOMPARE(state.colorMapAt(0), color0);
        QCOMPARE(*state.screenColorMapAt(0), screen0);
        QCOMPARE(state.entityLayer(0), layer0);

        // InsertColumn(1) & DeleteColumn(1) on Map 0 -> Map 1 completely untouched.
        state.mapInsertColumn(1);
        QCOMPARE(state.getMapSize(0), QSize(5, 3));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QCOMPARE(state.entityLayer(0).entities[0].x, static_cast<uint16_t>(2U));
        QCOMPARE(state.entityLayer(0).entities[1].x, static_cast<uint16_t>(3U));
        QCOMPARE(state.entityLayer(0).zones[0].width, static_cast<uint16_t>(4U));
        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(4, 3));
        QCOMPARE(state.mapAt(0), map0);
        QCOMPARE(state.entityLayer(0), layer0);

        state.mapDeleteColumn(1);
        QCOMPARE(state.getMapSize(0), QSize(3, 3));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QCOMPARE(state.entityLayer(0).entities.size(), static_cast<size_t>(2U));
        QCOMPARE(state.entityLayer(0).entities[0].x, static_cast<uint16_t>(1U));
        QCOMPARE(state.entityLayer(0).entities[1].x, static_cast<uint16_t>(2U));
        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(4, 3));
        QCOMPARE(state.mapAt(0), map0);
        QCOMPARE(state.colorMapAt(0), color0);
        QCOMPARE(*state.screenColorMapAt(0), screen0);
        QCOMPARE(state.entityLayer(0), layer0);
        QCOMPARE(state.mapAt(1), map1);
    }

    // 2. Temporary-uniformity edge case: Map 0 (6x4) grows to 6x5 (matching Map 1's 6x5);
    //    undo() must STILL shrink only Map 0 back to 6x4 and never touch Map 1.
    {
        State state;
        QVERIFY(state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            { QSize(6, 4), QSize(6, 5) },
            { State::MapBuffer(24U, 1U), State::MapBuffer(30U, 7U) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_HIRES));
        state.setMapIndex(0);
        state.clearUndoStack();

        state.mapInsertRow(2);
        QCOMPARE(state.getMapSize(0), QSize(6, 5));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QVERIFY(state.hasUniformMapSizes());

        state.undo();
        QCOMPARE(state.getMapSize(0), QSize(6, 4));
        QCOMPARE(state.getMapSize(1), QSize(6, 5));
        QVERIFY(!state.hasUniformMapSizes());
    }
}

void TestStateAndCommands::testTextToBitmapSwitchHeterogeneousMaps()
{
    State state;
    QVERIFY(state.assignImportedBuffersVariableMaps(
        State::makeDefaultCharsetBuffer(256),
        State::makeDefaultTileColorsBuffer(256),
        { QSize(4, 3), QSize(10, 8) },
        { State::MapBuffer(12U, 1U), State::MapBuffer(80U, 2U) },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_HIRES));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    // Active map is the smaller Map 0 (12 cells).
    state.setMapIndex(0);
    state.clearUndoStack();

    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(2U));
    QCOMPARE(state.screenColorMaps()[0].size(), static_cast<size_t>(12U));
    QCOMPARE(state.screenColorMaps()[1].size(), static_cast<size_t>(80U));

    // Switch to the larger Map 1 and write the last cell (index 79) across all planes.
    state.setMapIndex(1);
    state.mapPaint(QPoint(9, 7), 5, false);
    state.screenColorMapPaint(QPoint(9, 7), 0x73U);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(9, 7)), 5);
    QCOMPARE(state.getScreenColorFromMap(1, QPoint(9, 7)), 0x73);

    state.undo();
    state.undo();
    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QVERIFY(!state.hasAnyScreenColorMap());
    QCOMPARE(state.screenColorMapAt(0), nullptr);
    QCOMPARE(state.screenColorMapAt(1), nullptr);
}

void TestStateAndCommands::testMapColorOverrideCommandsMulticolorGatingAndRenderer()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    // Char 1: alternating 2-bit pairs 11 10 01 00 = 0xE4 on every row.
    std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0xE4U });
    state.setCharsetBytes(charset.data(), charset.size());
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 1U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 12U); // >= 8 -> multicolor ON on base
    state.setPenColorDirect(State::PEN_BACKGROUND3, 4U);

    QVERIFY(state.replaceMaps(
        QSize(2, 1),
        { State::MapBuffer { 1U, 0U }, State::MapBuffer { 1U, 0U } }));

    State::MapColorOverride map0_override;
    map0_override.enabled = true;
    // Map 0 override FG = 3 (< 8 -> Hi-Res even in CHARACTER_MODE_MULTICOLOR!).
    map0_override.penColors = { 2U, 5U, 6U, 3U, 8U };
    state.setMapColorOverrideDirect(0, map0_override);
    state.setMapIndex(0);
    state.clearUndoStack();

    // 1. Multicolor bit-3 gating respects MapColorOverride.
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    QVERIFY(!state.shouldBeDisplayedInMulticolorForChar(1));
    state.setMapIndex(1);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    QVERIFY(state.shouldBeDisplayedInMulticolorForChar(1));

    // Render Map 0 while Map 1 is active: pixel (0,0) has bit 7 == 1 -> Hi-Res FG color 3;
    // pixel (2,0) has bit 5 == 1 -> Hi-Res FG color 3; pixel (3,0) has bit 4 == 0 -> BG color 2.
    const QImage rendered_map0 = DocumentImageRenderer::renderMap(state, 0, false);
    QCOMPARE(QColor::fromRgba(rendered_map0.pixel(0, 0)), Palette::getColor(3));
    QCOMPARE(QColor::fromRgba(rendered_map0.pixel(2, 0)), Palette::getColor(3));
    QCOMPARE(QColor::fromRgba(rendered_map0.pixel(3, 0)), Palette::getColor(2));

    // 2. SetColorCommand cross-map undo/redo preserves override vs base isolation.
    state.setMapIndex(0);
    state.setColorForPen(State::PEN_BACKGROUND, 10);
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(10U));
    QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), static_cast<uint8_t>(0U));

    state.setMapIndex(1);
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(2U));
    QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), static_cast<uint8_t>(0U));

    state.setMapIndex(1);
    state.redo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(10U));

    // Reverse direction: edit base pen on Map 1 (no override), undo while on Map 0 (override enabled).
    state.setMapIndex(1);
    state.setColorForPen(State::PEN_BACKGROUND, 15);
    QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), static_cast<uint8_t>(15U));
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(10U));

    state.setMapIndex(0);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), static_cast<uint8_t>(0U));
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(10U));

    // 3. _setColorForPenForChar respects MapColorOverride for global pens + cross-map undo.
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    state.setMapIndex(0);
    state.setColorForPenForChar(State::PEN_BACKGROUND, 13, 1);
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(13U));
    QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), static_cast<uint8_t>(0U));
    state.setMapIndex(1);
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.mapColorOverride(0).penColors[State::PEN_BACKGROUND], static_cast<uint8_t>(10U));

    // 4. DocumentImageRenderer::drawCharGlyphToImage across modes & PER_CHAR map_coord.
    const uint8_t test_glyph[8] { 0xE4U, 0xE4U, 0xE4U, 0xE4U, 0xE4U, 0xE4U, 0xE4U, 0xE4U };
    QImage canvas(16, 8, QImage::Format_ARGB32);
    canvas.fill(Qt::black);

    // Multicolor with Map 1 (FG=12 -> multicolor ON, pen 11 -> 12 & 7 == 4, pen 10 -> MC2=7, pen 01 -> MC1=1, pen 00 -> BG=0).
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    DocumentImageRenderer::drawCharGlyphToImage(state, canvas, 0, 0, test_glyph, 1, 1, 1);
    QCOMPARE(QColor::fromRgba(canvas.pixel(0, 0)), Palette::getColor(4));
    QCOMPARE(QColor::fromRgba(canvas.pixel(2, 0)), Palette::getColor(7));
    QCOMPARE(QColor::fromRgba(canvas.pixel(4, 0)), Palette::getColor(1));
    QCOMPARE(QColor::fromRgba(canvas.pixel(6, 0)), Palette::getColor(0));

    // ECM bank 2 (char 129 = bank 2, phys 1 -> BG = PEN_MULTICOLOR2 = 7 on Map 1).
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    DocumentImageRenderer::drawCharGlyphToImage(state, canvas, 8, 0, test_glyph, 129, 129, 1);
    QCOMPARE(QColor::fromRgba(canvas.pixel(8, 0)), Palette::getColor(12));
    QCOMPARE(QColor::fromRgba(canvas.pixel(11, 0)), Palette::getColor(7));

    // PER_CHAR with map_coord sampling cell Color RAM.
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setMapIndex(1);
    state.colorMapPaint(QPoint(0, 0), 9);
    DocumentImageRenderer::drawCharGlyphToImage(state, canvas, 0, 0, test_glyph, 1, 1, 1, QPoint(0, 0));
    QCOMPARE(QColor::fromRgba(canvas.pixel(0, 0)), Palette::getColor(9));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testOpenFilePreservesAtariKeymapAndAssignImportedResetsTier3()
{
    // 1. State::openFile() preserves Atari keyboard mapping stored in a .vchar64proj file.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString project_path = temp_dir.filePath(QStringLiteral("atari_project.vchar64proj"));

    {
        State save_state;
        save_state.setHardwarePlatformDirect(vchar64::HardwarePlatform::kAtari8BitAntic);
        vchar64::KeyMapConfig atari_keymap;
        atari_keymap.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        save_state.setKeyMapConfigDirect(atari_keymap);
        QCOMPARE(save_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

        const vchar64::Result<void> save_result = save_state.saveProject(project_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.errorMessage()));
    }

    {
        State load_state;
        QCOMPARE(load_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        const vchar64::Result<vchar64::ImportReport> load_result = load_state.openFile(project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.errorMessage()));
        QCOMPARE(load_state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
        QCOMPARE(load_state.keyMapConfig().preset, vchar64::KeyMapPreset::kAtari8BitInternal);
        QCOMPARE(load_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
    }

    // 2. State::assignImportedBuffers() resets Tier-3 metadata (AnimationSet, HardwarePlatform, KeyMapConfig).
    {
        State state;
        vchar64::AnimationSet anim_set;
        anim_set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Water"),
            1U,
            { vchar64::TileAnimationFrame { 1U, 6U }, vchar64::TileAnimationFrame { 2U, 6U } },
            false });
        state.setAnimationSetDirect(anim_set);
        state.setHardwarePlatformDirect(vchar64::HardwarePlatform::kAtari8BitAntic);
        vchar64::KeyMapConfig custom_keymap;
        custom_keymap.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        state.setKeyMapConfigDirect(custom_keymap);
        QVERIFY(state.hasAnimations());
        QVERIFY(state.hasCustomHardwareProfile());
        QVERIFY(state.hasCustomKeyMap());

        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(),
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 4),
            State::MapBuffer(16U, 0U)));
        QVERIFY(!state.hasAnimations());
        QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kC64VicII);
        QVERIFY(!state.hasCustomHardwareProfile());
        QVERIFY(!state.hasCustomKeyMap());
    }
}

void TestStateAndCommands::testCharInsertDelete1x1TileMetadataAndSnapshotMapsOptimization()
{
    // 1. _charInsertAt and _charDeleteAt shift 1x1 Formulaic tile metadata + lossless Undo.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        std::fill_n(charset.data() + 3U * 8U, 8U, uint8_t { 0x33U });
        std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0x55U });
        std::fill_n(charset.data() + 6U * 8U, 8U, uint8_t { 0x66U });
        state.setCharsetBytes(charset.data(), charset.size());
        QVERIFY(state.replaceMap(QSize(3, 1), State::MapBuffer { 3U, 5U, 6U }));

        state.setTileColorDirect(3, 2U);
        state.setTileColorDirect(5, 7U);
        state.setTileColorDirect(6, 9U);
        state.setTileScreenColorDirect(5, 0x42U);
        state.setTileTagDirect(3, 11U);
        state.setTileTagDirect(5, 22U);
        state.setTileTagDirect(6, 33U);
        state.setTileNameDirect(3, QStringLiteral("Three"));
        state.setTileNameDirect(5, QStringLiteral("Five"));
        state.setTileNameDirect(6, QStringLiteral("Six"));

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[5] = vchar64::GlyphSpacingMetric { 1, 6U, U'E' };
        kerning.glyphs[6] = vchar64::GlyphSpacingMetric { 2, 7U, U'F' };
        kerning.pairs.push_back(vchar64::KerningPair { 5U, 6U, -2 });
        state.setFontKerningDirect(kerning);

        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("Ground");
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Dirt"), QColor(Qt::green) });
        terrain_set.tileMasks[5U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 1U, 0U } };
        terrain_set.tileMasks[6U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 1U } };
        state.setTerrainSetsDirect({ terrain_set });

        vchar64::AnimationSet anim_set;
        anim_set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Torch"),
            5U,
            { vchar64::TileAnimationFrame { 5U, 6U }, vchar64::TileAnimationFrame { 6U, 6U } },
            false });
        anim_set.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("Fall"),
            5U,
            vchar64::CycleDirection::kDown,
            4U,
            false });
        state.setAnimationSetDirect(anim_set);
        state.clearUndoStack();

        const State::TileColorsBuffer original_tile_colors = state.tileColors();
        const std::vector<vchar64::TerrainSet> original_terrains = state.terrainSets();
        const vchar64::AnimationSet original_animations = state.animationSet();
        const vchar64::FontKerningTable original_kerning = state.fontKerning();

        QSignalSpy spy_tags(&state, &State::tileTagUpdated);
        QSignalSpy spy_names(&state, &State::tileNameUpdated);
        QSignalSpy spy_kerning(&state, &State::fontKerningUpdated);
        QSignalSpy spy_terrains(&state, &State::terrainSetsUpdated);
        QSignalSpy spy_anims(&state, &State::animationsUpdated);
        QSignalSpy spy_colors(&state, &State::colorPropertiesUpdated);

        // Insert blank slot at 4 -> 3 stays at 3, 5 -> 6, 6 -> 7.
        state.charInsertAt(4);
        QCOMPARE(state.tileColors()[3], static_cast<uint8_t>(2U));
        QCOMPARE(state.tileColors()[4], State::TILE_COLORS_DEFAULT);
        QCOMPARE(state.tileColors()[6], static_cast<uint8_t>(7U));
        QCOMPARE(state.tileColors()[7], static_cast<uint8_t>(9U));
        QCOMPARE(state.tileScreenColors()[6], static_cast<uint8_t>(0x42U));
        QCOMPARE(state.getTileTag(3), static_cast<uint8_t>(11U));
        QCOMPARE(state.getTileTag(4), static_cast<uint8_t>(0U));
        QCOMPARE(state.getTileTag(6), static_cast<uint8_t>(22U));
        QCOMPARE(state.getTileTag(7), static_cast<uint8_t>(33U));
        QCOMPARE(state.getTileName(3), QStringLiteral("Three"));
        QCOMPARE(state.getTileName(4), QString());
        QCOMPARE(state.getTileName(6), QStringLiteral("Five"));
        QCOMPARE(state.getTileName(7), QStringLiteral("Six"));
        QCOMPARE(state.fontKerning().glyphs[6].advanceWidth, static_cast<uint16_t>(6U));
        QCOMPARE(state.fontKerning().pairDelta(6U, 7U), static_cast<int16_t>(-2));
        QVERIFY(state.terrainSets()[0].tileMasks.count(6U) == 1U);
        QVERIFY(state.terrainSets()[0].tileMasks.count(7U) == 1U);
        QVERIFY(state.terrainSets()[0].tileMasks.count(5U) == 0U);
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, static_cast<uint16_t>(6U));
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, static_cast<uint16_t>(6U));
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, static_cast<uint16_t>(7U));
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(6U));
        QCOMPARE(spy_tags.count(), 1);
        QCOMPARE(spy_names.count(), 1);
        QCOMPARE(spy_kerning.count(), 1);
        QCOMPARE(spy_terrains.count(), 1);
        QCOMPARE(spy_anims.count(), 1);
        QVERIFY(spy_colors.count() >= 1);

        // Undo restores all metadata including AnimationSet and TerrainSets losslessly.
        state.undo();
        QCOMPARE(state.tileColors(), original_tile_colors);
        QCOMPARE(state.getTileTag(5), static_cast<uint8_t>(22U));
        QCOMPARE(state.getTileName(5), QStringLiteral("Five"));
        QCOMPARE(state.fontKerning(), original_kerning);
        QCOMPARE(state.terrainSets(), original_terrains);
        QCOMPARE(state.animationSet(), original_animations);

        // Delete slot 5 -> slot 6 shifts down to 5 across all metadata.
        state.charDeleteAt(5);
        QCOMPARE(state.tileColors()[3], static_cast<uint8_t>(2U));
        QCOMPARE(state.tileColors()[5], static_cast<uint8_t>(9U));
        QCOMPARE(state.getTileTag(5), static_cast<uint8_t>(33U));
        QCOMPARE(state.getTileName(5), QStringLiteral("Six"));
        QCOMPARE(state.fontKerning().glyphs[5].advanceWidth, static_cast<uint16_t>(7U));
        QCOMPARE(state.fontKerning().pairDelta(5U, 6U), static_cast<int16_t>(0));
        QVERIFY(state.terrainSets()[0].tileMasks.count(5U) == 1U);
        QCOMPARE(state.terrainSets()[0].tileMasks.at(5U).sides[1], static_cast<uint8_t>(1U));
        QVERIFY(state.terrainSets()[0].tileMasks.count(6U) == 0U);
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, static_cast<uint16_t>(5U));

        state.undo();
        QCOMPARE(state.tileColors(), original_tile_colors);
        QCOMPARE(state.fontKerning(), original_kerning);
        QCOMPARE(state.terrainSets(), original_terrains);
        QCOMPARE(state.animationSet(), original_animations);
    }

    // 2. Arbitrary-layout SwapChars skips map copy cleanly while SwapTiles still restores maps on undo.
    {
        State state;
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(),
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0U, 1U, 2U, 3U },
            State::CHARACTER_MODE_HIRES));
        state.clearUndoStack();

        state.swapChars(1, 2);
        QCOMPARE(state.getTileCharIndex(1, 0, 0), 2);
        QCOMPARE(state.map(), (State::MapBuffer { 1U, 2U }));
        state.undo();
        QCOMPARE(state.getTileCharIndex(1, 0, 0), 1);
        QCOMPARE(state.map(), (State::MapBuffer { 1U, 2U }));

        state.swapTiles(1, 2);
        QCOMPARE(state.map(), (State::MapBuffer { 2U, 1U }));
        state.undo();
        QCOMPARE(state.map(), (State::MapBuffer { 1U, 2U }));
    }
}

void TestStateAndCommands::testFormulaicSheetLayoutPersistenceOptimizerAndClipboard()
{
    // 1. 2D Charset Sheet geometry & exact inverse mapping (Boulder Dash 16-col 2x2).
    const State::TileProperties sheet_2x2 { QSize(2, 2), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 };
    QCOMPARE(State::formulaMaxTiles(sheet_2x2, 256), 64);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 0, 0, 0, 256), 0x00);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 0, 1, 0, 256), 0x01);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 0, 0, 1, 256), 0x10);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 0, 1, 1, 256), 0x11);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 18, 0, 0, 256), 0x44);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 18, 1, 0, 256), 0x45);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 18, 0, 1, 256), 0x54);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 18, 1, 1, 256), 0x55);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 24, 0, 0, 256), 0x60);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x2, 63, 1, 1, 256), 0xFF);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x2, 0x44, 256), 18);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x2, 0x55, 256), 18);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x2, 0x60, 256), 24);

    // Non-dividing 3x3 on 16-col sheet -> 5x5 = 25 disjoint tiles.
    const State::TileProperties sheet_3x3 { QSize(3, 3), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 };
    QCOMPARE(State::formulaMaxTiles(sheet_3x3, 256), 25);
    QCOMPARE(State::formulaTileCharIndex(sheet_3x3, 5, 0, 0, 256), 3 * 16);
    QCOMPARE(State::formulaTileCharIndex(sheet_3x3, 5, 2, 2, 256), 5 * 16 + 2);

    // Asymmetric 2x3 on 16-col sheet -> 8 cols x 5 rows = 40 disjoint tiles
    // (catches width/height cross-wiring because 3x2 would give 5 cols x 8 rows).
    const State::TileProperties sheet_2x3 { QSize(2, 3), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 };
    QCOMPARE(State::formulaMaxTiles(sheet_2x3, 256), 40);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x3, 9, 0, 0, 256), 0x32);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x3, 9, 1, 0, 256), 0x33);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x3, 9, 0, 1, 256), 0x42);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x3, 9, 1, 2, 256), 0x53);
    QCOMPARE(State::formulaTileCharIndex(sheet_2x3, 39, 1, 2, 256), 0xEF);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x3, 0x32, 256), 9);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x3, 0x53, 256), 9);
    QCOMPARE(State::formulaTileFromCharIndex(sheet_2x3, 0xEF, 256), 39);

    // 2. State lifecycle, copyTileFromIndex, and .vchar64proj v6 round-trip.
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
    for (int char_index = 0; char_index < 256; ++char_index) {
        for (int row = 0; row < 8; ++row) {
            charset[static_cast<size_t>(char_index * 8 + row)] = static_cast<uint8_t>((char_index + row * 3) & 0xFF);
        }
    }
    const State::MapBuffer map_cells { 18U, 24U, 0U, 63U };
    QVERIFY(state.assignImportedBuffers(
        charset,
        State::makeDefaultTileColorsBuffer(),
        QSize(2, 2),
        { map_cells },
        /*newColorMaps=*/ { },
        sheet_2x2,
        /*tileTable=*/ { },
        State::CHARACTER_MODE_MULTICOLOR));
    QCOMPARE(state.maxTiles(), 64);
    QVERIFY(!state.isArbitraryTileLayout());
    QCOMPARE(state.getTileCharIndex(18, 0, 0), 0x44);
    QCOMPARE(state.getTileCharIndex(18, 1, 1), 0x55);
    QCOMPARE(state.getTileIndexFromCharIndex(0x55), 18);
    QVERIFY(!state.hasAliasedSubChars(18));

    std::array<uint8_t, 32> copied_tile { };
    state.copyTileFromIndex(18, copied_tile.data(), static_cast<int>(copied_tile.size()));
    QCOMPARE(copied_tile[0], charset[0x44 * 8]);
    QCOMPARE(copied_tile[8], charset[0x45 * 8]);
    QCOMPARE(copied_tile[16], charset[0x54 * 8]);
    QCOMPARE(copied_tile[24], charset[0x55 * 8]);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString project_path = temp_dir.filePath(QStringLiteral("sheet_roundtrip.vchar64proj"));
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, project_path);
    QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));

    State reloaded;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, project_path);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
    QCOMPARE(reloaded.getTileProperties(), sheet_2x2);
    QCOMPARE(reloaded.maxTiles(), 64);
    QCOMPARE(reloaded.charset(), charset);
    QCOMPARE(reloaded.map(), map_cells);
    QCOMPARE(reloaded.getTileCharIndex(18, 1, 1), 0x55);

    // 3. Raw binary export produces byte-for-byte identical charset and map (no tile table).
    State::ExportProperties export_properties = reloaded.exportProperties();
    export_properties.format = State::EXPORT_FORMAT_RAW;
    export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP);
    reloaded.setExportProperties(export_properties);
    const QString raw_base = temp_dir.filePath(QStringLiteral("sheet_export.bin"));
    const vchar64::Result<void> export_result = StateExport::exportProjectAssets(
        reloaded,
        raw_base,
        export_properties,
        State::EXPORT_FORMAT_RAW);
    QVERIFY2(export_result.isOk(), qPrintable(export_result.errorMessage()));
    QFile exported_charset_file(State::filenameFixSuffix(raw_base, State::EXPORT_FEATURE_CHARSET));
    QVERIFY(exported_charset_file.open(QIODevice::ReadOnly));
    const QByteArray exported_charset = exported_charset_file.readAll();
    QCOMPARE(static_cast<size_t>(exported_charset.size()), charset.size());
    QCOMPARE(std::memcmp(exported_charset.constData(), charset.data(), charset.size()), 0);
    QFile exported_map_file(State::filenameFixSuffix(raw_base, State::EXPORT_FEATURE_MAP));
    QVERIFY(exported_map_file.open(QIODevice::ReadOnly));
    const QByteArray exported_map = exported_map_file.readAll();
    QCOMPARE(exported_map.size(), qsizetype { 4 });
    QCOMPARE(static_cast<uint8_t>(exported_map[0]), uint8_t { 18U });
    QCOMPARE(static_cast<uint8_t>(exported_map[1]), uint8_t { 24U });
    QCOMPARE(static_cast<uint8_t>(exported_map[2]), uint8_t { 0U });
    QCOMPARE(static_cast<uint8_t>(exported_map[3]), uint8_t { 63U });

    // 4. AssetOptimizer preserves TILE_LAYOUT_FORMULA_SHEET during in-place tile sorting.
    vchar64::AssetOptimizationOptions sort_options;
    sort_options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
    const vchar64::AssetOptimizationPlan plan = vchar64::planAssetOptimization(reloaded, sort_options);
    QCOMPARE(plan.afterSnapshot.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
    QCOMPARE(plan.afterSnapshot.tileProperties.interleaved, 16);
    QVERIFY(!plan.stats.convertedToArbitrary);

    // 5. ClipboardCodec round-trip for TILE_LAYOUT_FORMULA_SHEET tiles.
    ClipboardPayload clipboard_input;
    clipboard_input.type = State::CopyRange::TILES;
    clipboard_input.offset = 18;
    clipboard_input.blockSize = 1;
    clipboard_input.skip = 0;
    clipboard_input.count = 1;
    clipboard_input.sourceRowWidth = 8;
    clipboard_input.tileProperties = sheet_2x2;
    clipboard_input.charset = charset;
    clipboard_input.tileColors = reloaded.tileColors();
    const QByteArray encoded_clipboard = ClipboardCodec::serialize(clipboard_input);
    QVERIFY(!encoded_clipboard.isEmpty());
    const vchar64::Result<ClipboardPayload> decoded_clipboard = ClipboardCodec::deserialize(encoded_clipboard);
    QVERIFY2(decoded_clipboard.isOk(), qPrintable(decoded_clipboard.errorMessage()));
    QCOMPARE(decoded_clipboard.value().tileProperties, sheet_2x2);

    // 6. Asymmetric 2x3 sheet tiles and non-square 3x2 map round-trip through
    //    State, copyTileFromIndex, .vchar64proj v6, and ClipboardCodec.
    {
        State asymmetric_state;
        const State::MapBuffer asymmetric_map { 1U, 9U, 15U, 24U, 0U, 39U };
        QVERIFY(asymmetric_state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 2),
            { asymmetric_map },
            /*newColorMaps=*/ { },
            sheet_2x3,
            /*tileTable=*/ { },
            State::CHARACTER_MODE_MULTICOLOR));
        QCOMPARE(asymmetric_state.maxTiles(), 40);
        QCOMPARE(asymmetric_state.mapSize(), QSize(3, 2));
        QCOMPARE(asymmetric_state.getTileIndexFromMap(QPoint(2, 0)), 15);
        QCOMPARE(asymmetric_state.getTileIndexFromMap(QPoint(0, 1)), 24);
        QCOMPARE(asymmetric_state.getTileIndexFromMap(QPoint(2, 1)), 39);
        QCOMPARE(asymmetric_state.getTileCharIndex(9, 1, 2), 0x53);

        std::array<uint8_t, 48> copied_asymmetric_tile { };
        asymmetric_state.copyTileFromIndex(
            9,
            copied_asymmetric_tile.data(),
            static_cast<int>(copied_asymmetric_tile.size()));
        QCOMPARE(copied_asymmetric_tile[0], charset[0x32 * 8]);
        QCOMPARE(copied_asymmetric_tile[8], charset[0x33 * 8]);
        QCOMPARE(copied_asymmetric_tile[16], charset[0x42 * 8]);
        QCOMPARE(copied_asymmetric_tile[24], charset[0x43 * 8]);
        QCOMPARE(copied_asymmetric_tile[32], charset[0x52 * 8]);
        QCOMPARE(copied_asymmetric_tile[40], charset[0x53 * 8]);

        const QString asymmetric_project_path = temp_dir.filePath(QStringLiteral("sheet_2x3_roundtrip.vchar64proj"));
        const vchar64::Result<qint64> asymmetric_save_result = StateExport::saveVChar64(
            asymmetric_state,
            asymmetric_project_path);
        QVERIFY2(asymmetric_save_result.isOk(), qPrintable(asymmetric_save_result.errorMessage()));

        State reloaded_asymmetric;
        const vchar64::Result<vchar64::ImportReport> asymmetric_load_result = StateImport::loadVChar64(
            reloaded_asymmetric,
            asymmetric_project_path);
        QVERIFY2(asymmetric_load_result.isOk(), qPrintable(asymmetric_load_result.errorMessage()));
        QCOMPARE(reloaded_asymmetric.getTileProperties(), sheet_2x3);
        QCOMPARE(reloaded_asymmetric.maxTiles(), 40);
        QCOMPARE(reloaded_asymmetric.mapSize(), QSize(3, 2));
        QCOMPARE(reloaded_asymmetric.map(), asymmetric_map);
        QCOMPARE(reloaded_asymmetric.getTileCharIndex(9, 1, 2), 0x53);

        ClipboardPayload asymmetric_clipboard_input;
        asymmetric_clipboard_input.type = State::CopyRange::TILES;
        asymmetric_clipboard_input.offset = 9;
        asymmetric_clipboard_input.blockSize = 1;
        asymmetric_clipboard_input.skip = 0;
        asymmetric_clipboard_input.count = 1;
        asymmetric_clipboard_input.sourceRowWidth = 8;
        asymmetric_clipboard_input.tileProperties = sheet_2x3;
        asymmetric_clipboard_input.charset = charset;
        asymmetric_clipboard_input.tileColors = reloaded_asymmetric.tileColors();
        const QByteArray encoded_asymmetric = ClipboardCodec::serialize(asymmetric_clipboard_input);
        QVERIFY(!encoded_asymmetric.isEmpty());
        const vchar64::Result<ClipboardPayload> decoded_asymmetric = ClipboardCodec::deserialize(encoded_asymmetric);
        QVERIFY2(decoded_asymmetric.isOk(), qPrintable(decoded_asymmetric.errorMessage()));
        QCOMPARE(decoded_asymmetric.value().tileProperties, sheet_2x3);
    }
}

void TestStateAndCommands::testFormulaSheetToBitmapModeConversionPersistenceAndUndo()
{
    // Regression for B-01: transitioning from Text/ECM `TILE_LAYOUT_FORMULA_SHEET`
    // to Bitmap Hi-Res or Bitmap Multicolor must materialize a Bitmap-legal
    // Arbitrary tile table so saveVChar64() -> loadVChar64() round-trips cleanly
    // and undo() losslessly restores the original 2D sheet layout.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const State::TileProperties sheet_2x2 {
        QSize(2, 2),
        16,
        State::TILE_LAYOUT_FORMULA_SHEET,
        0,
    };

    for (const State::CharacterMode source_mode : {
             State::CHARACTER_MODE_HIRES,
             State::CHARACTER_MODE_EXTENDED_COLOR,
         }) {
        for (const State::CharacterMode bitmap_mode : {
                 State::CHARACTER_MODE_BITMAP_HIRES,
                 State::CHARACTER_MODE_BITMAP_MULTICOLOR,
             }) {
            State state;
            if (source_mode != State::CHARACTER_MODE_HIRES) {
                state.setCharacterMode(source_mode);
            }
            QVERIFY(state.setTilePropertiesDirect(sheet_2x2));
            QCOMPARE(state.characterMode(), source_mode);
            QCOMPARE(state.maxTiles(), 64);

            State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
            charset[0x00U * 8U] = 0x11U;
            charset[0x01U * 8U] = 0x22U;
            charset[0x10U * 8U] = 0x33U;
            charset[0x11U * 8U] = 0x44U;
            charset[0x02U * 8U] = 0x55U;
            charset[0x03U * 8U] = 0x66U;
            charset[0x12U * 8U] = 0x77U;
            charset[0x13U * 8U] = 0x88U;
            state.setCharsetBytes(charset.data(), charset.size());
            state.mapPaint(QPoint(0, 0), 0, false);
            state.mapPaint(QPoint(1, 0), 1, false);
            state.clearUndoStack();

            QSignalSpy tile_props_spy(&state, &State::tilePropertiesUpdated);
            QSignalSpy tile_comp_spy(&state, &State::tileCompositionUpdated);
            const uint64_t rev_before = state.tileTableRevision();

            state.setCharacterMode(bitmap_mode);

            QCOMPARE(state.characterMode(), bitmap_mode);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
            QCOMPARE(state.tileProperties().interleaved, 1);
            QCOMPARE(state.tileProperties().size, QSize(2, 2));
            QCOMPARE(state.maxTiles(), 64);
            QVERIFY(state.tileTableRevision() > rev_before);
            QVERIFY(tile_props_spy.count() >= 1);
            QVERIFY(tile_comp_spy.count() >= 1);

            // Verify exact 2D sheet mapping was preserved into the Arbitrary tile table.
            QCOMPARE(state.getTileCharIndex(0, 0, 0), 0x00);
            QCOMPARE(state.getTileCharIndex(0, 1, 0), 0x01);
            QCOMPARE(state.getTileCharIndex(0, 0, 1), 0x10);
            QCOMPARE(state.getTileCharIndex(0, 1, 1), 0x11);
            QCOMPARE(state.getTileCharIndex(1, 0, 0), 0x02);
            QCOMPARE(state.getTileCharIndex(1, 1, 0), 0x03);
            QCOMPARE(state.getTileCharIndex(1, 0, 1), 0x12);
            QCOMPARE(state.getTileCharIndex(1, 1, 1), 0x13);

            // Save and reload must succeed without HeaderOutOfBounds lockout.
            const QString project_path = temp_dir.filePath(
                QStringLiteral("b01_sheet_%1_to_%2.vchar64proj")
                    .arg(static_cast<int>(source_mode))
                    .arg(static_cast<int>(bitmap_mode)));
            const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, project_path);
            QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));

            State reloaded;
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, project_path);
            QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
            QCOMPARE(reloaded.characterMode(), bitmap_mode);
            QCOMPARE(reloaded.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
            QCOMPARE(reloaded.maxTiles(), 64);
            QCOMPARE(reloaded.getTileCharIndex(0, 1, 1), 0x11);
            QCOMPARE(reloaded.getTileCharIndex(1, 1, 1), 0x13);
            QCOMPARE(reloaded.getTileIndexFromMap(QPoint(1, 0)), 1);

            // Undo must losslessly restore the source mode and TILE_LAYOUT_FORMULA_SHEET.
            state.undo();
            QCOMPARE(state.characterMode(), source_mode);
            QCOMPARE(state.tileProperties(), sheet_2x2);
            QCOMPARE(state.maxTiles(), 64);
            QVERIFY(state.tileTable().empty());
            QCOMPARE(state.getTileCharIndex(0, 1, 1), 0x11);
            QCOMPARE(state.getTileCharIndex(1, 1, 1), 0x13);

            // Redo must re-apply the exact Bitmap conversion symmetrically, and a
            // second undo must restore the source sheet layout cleanly again.
            state.redo();
            QCOMPARE(state.characterMode(), bitmap_mode);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
            QCOMPARE(state.tileProperties().interleaved, 1);
            QCOMPARE(state.maxTiles(), 64);
            QCOMPARE(state.getTileCharIndex(0, 1, 1), 0x11);
            QCOMPARE(state.getTileCharIndex(1, 1, 1), 0x13);

            state.undo();
            QCOMPARE(state.characterMode(), source_mode);
            QCOMPARE(state.tileProperties(), sheet_2x2);
            QCOMPARE(state.maxTiles(), 64);
            QVERIFY(state.tileTable().empty());
        }
    }
}

void TestStateAndCommands::testReplaceTilesetBoundsLazyEmptyAndMetadataClampUndo()
{
    State state;
    const State::TileProperties initial_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
    std::vector<uint16_t> initial_table { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U };
    QVERIFY(state.setTileTableDirect(initial_props, initial_table));

    // Place non-zero tag/name strictly on tail tile 6 (dropped when shrinking to 4 tiles).
    state.setTileTagDirect(6, 9U);
    state.setTileNameDirect(6, QStringLiteral("TailTile"));
    QVERIFY(!state.tileTags().empty());
    QVERIFY(!state.tileNames().empty());

    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("Ground");
    terrain.matchType = vchar64::TerrainMatchType::kEdge4;
    terrain.emptyTile = 7U;
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Dirt"), QColor(120, 80, 40) });
    terrain.tileMasks[2U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 0U, 0U } };
    terrain.tileMasks[6U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 0U } };
    state.setTerrainSetsDirect({ terrain });

    vchar64::AnimationSet animations;
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("KeptAnim"),
        2U,
        { { 2U, 4U }, { 6U, 5U }, { 3U, 6U } },
        false });
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("DroppedSource"),
        5U,
        { { 5U, 4U }, { 1U, 4U } },
        false });
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("AllFramesDropped"),
        1U,
        { { 6U, 4U }, { 7U, 4U } },
        false });
    state.setAnimationSetDirect(animations);
    state.clearUndoStack();

    // 1. Out-of-range new_tile_table entry (>= activeCharCount()) must be rejected cleanly.
    const State::TileProperties bad_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
    const std::vector<uint16_t> bad_table { 0U, 1U, 256U, 3U };
    state.replaceTileset(bad_props, bad_table);
    QCOMPARE(state.maxTiles(), 8);
    QCOMPARE(state.getUndoStack()->count(), 0);
    QCOMPARE(state.terrainSets().size(), size_t { 1U });
    QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 3U });

    // 2. Valid shrink to 4 tiles enforces lazy-empty cleanup and clamps terrains + animations.
    QSignalSpy terrain_spy(&state, &State::terrainSetsUpdated);
    QSignalSpy anim_spy(&state, &State::animationsUpdated);
    const State::TileProperties shrunk_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
    const std::vector<uint16_t> shrunk_table { 0U, 1U, 2U, 3U };
    state.replaceTileset(shrunk_props, shrunk_table);

    QCOMPARE(state.maxTiles(), 4);
    QVERIFY(state.tileTags().empty());
    QVERIFY(state.tileNames().empty());
    QVERIFY(terrain_spy.count() >= 1);
    QVERIFY(anim_spy.count() >= 1);

    QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 0U });
    QVERIFY(state.terrainSets()[0].tileMasks.count(2U) == 1U);
    QVERIFY(state.terrainSets()[0].tileMasks.count(6U) == 0U);

    QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 3U });

    // 3. Undo restores tags, names, terrains, and animations bit-for-bit; redo re-clamps.
    state.undo();
    QCOMPARE(state.maxTiles(), 8);
    QCOMPARE(state.getTileTag(6), uint8_t { 9U });
    QCOMPARE(state.getTileName(6), QStringLiteral("TailTile"));
    QCOMPARE(state.terrainSets(), std::vector<vchar64::TerrainSet> { terrain });
    QCOMPARE(state.animationSet(), animations);

    state.redo();
    QCOMPARE(state.maxTiles(), 4);
    QVERIFY(state.tileTags().empty());
    QVERIFY(state.tileNames().empty());
    QCOMPARE(state.terrainSets()[0].tileMasks.size(), size_t { 1U });
    QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
}

void TestStateAndCommands::testSwapTilesAnimationsAndFormulaicEcmConsistency()
{
    // 1. Formulaic non-ECM 2x2: swapTiles remaps tileAnimations + charCycles and emits animationsUpdated().
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Lava"),
            1U,
            { { 1U, 4U }, { 2U, 6U }, { 3U, 8U } },
            false });
        // Tile 1 owns chars 4..7; tile 2 owns chars 8..11.
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("ScrollTile1"),
            5U,
            vchar64::CycleDirection::kDown,
            3U,
            false });
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("ScrollTile2"),
            10U,
            vchar64::CycleDirection::kRight,
            5U,
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        QSignalSpy anim_spy(&state, &State::animationsUpdated);
        state.swapTiles(1, 2);

        QVERIFY(anim_spy.count() >= 1);
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[2].tileIndex, uint16_t { 3U });
        // Char 5 (sub-cell 1,0 of tile 1) swapped with char 9 (sub-cell 1,0 of tile 2);
        // char 10 (sub-cell 0,1 of tile 2) swapped with char 6 (sub-cell 0,1 of tile 1).
        QCOMPARE(state.animationSet().charCycles[0].charIndex, uint16_t { 9U });
        QCOMPARE(state.animationSet().charCycles[1].charIndex, uint16_t { 6U });

        state.undo();
        QCOMPARE(state.animationSet(), animations);
        state.redo();
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
        QCOMPARE(state.animationSet().charCycles[0].charIndex, uint16_t { 9U });
    }

    // 2. Formulaic 1x1 ECM: cross-bank swap rejected cleanly; same-bank swap remaps all 4 banks consistently.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setMapSize(QSize(4, 2));
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0xAAU });
        std::fill_n(charset.data() + 2U * 8U, 8U, uint8_t { 0x55U });
        state.setCharsetBytes(charset.data(), charset.size());

        // Map cells across all 4 ECM banks sharing physical glyphs 1 and 2.
        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 65, false); // bank 1, phys 1
        state.mapPaint(QPoint(2, 0), 129, false); // bank 2, phys 1
        state.mapPaint(QPoint(3, 0), 193, false); // bank 3, phys 1
        state.mapPaint(QPoint(0, 1), 2, false);
        state.mapPaint(QPoint(1, 1), 66, false); // bank 1, phys 2
        state.mapPaint(QPoint(2, 1), 130, false); // bank 2, phys 2
        state.mapPaint(QPoint(3, 1), 194, false); // bank 3, phys 2
        state.setTileTagDirect(65, 11U);
        state.setTileTagDirect(66, 22U);
        state.setCharColorDirect(1, 3U);
        state.setCharColorDirect(2, 4U);
        state.setCharColorDirect(65, 5U);
        state.setCharColorDirect(66, 6U);
        state.setCharColorDirect(129, 7U);
        state.setCharColorDirect(130, 8U);
        state.setCharColorDirect(193, 9U);
        state.setCharColorDirect(194, 10U);
        state.setCharMaterialDirect(1, 1U);
        state.setCharMaterialDirect(2, 2U);
        state.setCharMaterialDirect(65, 3U);
        state.setCharMaterialDirect(66, 4U);
        state.setCharMaterialDirect(129, 5U);
        state.setCharMaterialDirect(130, 6U);
        state.setCharMaterialDirect(193, 7U);
        state.setCharMaterialDirect(194, 8U);

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Bank1Anim"),
            65U,
            { { 65U, 4U }, { 194U, 4U } },
            false });
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("Bank2Cycle"),
            static_cast<uint16_t>(0x80U | 1U),
            vchar64::CycleDirection::kUp,
            2U,
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        // Cross-bank swaps (same physical slot 1 <-> 65, or different slot 1 <-> 66) must be rejected cleanly.
        state.swapTiles(1, 65);
        QCOMPARE(state.getUndoStack()->count(), 0);
        state.swapTiles(1, 66);
        QCOMPARE(state.getUndoStack()->count(), 0);
        QCOMPARE(state.charset()[1U * 8U], uint8_t { 0xAAU });
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 65);

        // Same-bank swap 1 <-> 2 remaps all 4 bank pairs (1<->2, 65<->66, 129<->130, 193<->194).
        state.swapTiles(1, 2);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charset()[1U * 8U], uint8_t { 0x55U });
        QCOMPARE(state.charset()[2U * 8U], uint8_t { 0xAAU });
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 66);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 130);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 194);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 65);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 129);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 1)), 193);
        QCOMPARE(state.getTileTag(65), uint8_t { 22U });
        QCOMPARE(state.getTileTag(66), uint8_t { 11U });
        // All 4 ECM banks of _charColors and _charMaterials must swap consistently!
        QCOMPARE(state.charColors()[1], uint8_t { 4U });
        QCOMPARE(state.charColors()[2], uint8_t { 3U });
        QCOMPARE(state.charColors()[65], uint8_t { 6U });
        QCOMPARE(state.charColors()[66], uint8_t { 5U });
        QCOMPARE(state.charColors()[129], uint8_t { 8U });
        QCOMPARE(state.charColors()[130], uint8_t { 7U });
        QCOMPARE(state.charColors()[193], uint8_t { 10U });
        QCOMPARE(state.charColors()[194], uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 2U });
        QCOMPARE(state.getCharMaterial(2), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(65), uint8_t { 4U });
        QCOMPARE(state.getCharMaterial(66), uint8_t { 3U });
        QCOMPARE(state.getCharMaterial(129), uint8_t { 6U });
        QCOMPARE(state.getCharMaterial(130), uint8_t { 5U });
        QCOMPARE(state.getCharMaterial(193), uint8_t { 8U });
        QCOMPARE(state.getCharMaterial(194), uint8_t { 7U });
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 66U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 66U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 193U });
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(0x80U | 2U));

        state.undo();
        QCOMPARE(state.charset()[1U * 8U], uint8_t { 0xAAU });
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 65);
        QCOMPARE(state.getTileTag(65), uint8_t { 11U });
        QCOMPARE(state.charColors()[65], uint8_t { 5U });
        QCOMPARE(state.charColors()[193], uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(65), uint8_t { 3U });
        QCOMPARE(state.getCharMaterial(193), uint8_t { 7U });
        QCOMPARE(state.animationSet(), animations);
    }

    // 3. Bank-straddling 3x3 Formulaic ECM swap is cleanly rejected without mutating state.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(3, 3), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.clearUndoStack();
        state.swapTiles(0, 1);
        QCOMPARE(state.getUndoStack()->count(), 0);
    }
}

void TestStateAndCommands::testSwapCharsAnimationsAndKerningRemap()
{
    // 1. 1x1 Formulaic non-ECM: swapChars remaps charCycles, tileAnimations, and fontKerning + signals.
    {
        State state;
        vchar64::AnimationSet animations;
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("WaterCycle"),
            2U,
            vchar64::CycleDirection::kDown,
            4U,
            false });
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("TorchAnim"),
            2U,
            { { 2U, 5U }, { 5U, 7U }, { 9U, 3U } },
            false });
        state.setAnimationSetDirect(animations);

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.resize(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[2] = vchar64::GlyphSpacingMetric { 1, 6U, U'A' };
        kerning.glyphs[5] = vchar64::GlyphSpacingMetric { 2, 7U, U'V' };
        kerning.pairs.push_back(vchar64::KerningPair { 2U, 5U, -2 });
        kerning.pairs.push_back(vchar64::KerningPair { 9U, 2U, -1 });
        kerning.normalize(256, 8);
        state.setFontKerningDirect(kerning);
        state.clearUndoStack();

        QSignalSpy anim_spy(&state, &State::animationsUpdated);
        QSignalSpy kern_spy(&state, &State::fontKerningUpdated);
        state.swapChars(2, 5);

        QVERIFY(anim_spy.count() >= 1);
        QVERIFY(kern_spy.count() >= 1);
        QCOMPARE(state.animationSet().charCycles[0].charIndex, uint16_t { 5U });
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 5U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 5U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[2].tileIndex, uint16_t { 9U });
        QCOMPARE(state.fontKerning().glyphs[5], (vchar64::GlyphSpacingMetric { 1, 6U, U'A' }));
        QCOMPARE(state.fontKerning().glyphs[2], (vchar64::GlyphSpacingMetric { 2, 7U, U'V' }));
        QCOMPARE(state.fontKerning().pairDelta(5U, 2U), int16_t { -2 });
        QCOMPARE(state.fontKerning().pairDelta(9U, 5U), int16_t { -1 });

        state.undo();
        QCOMPARE(state.animationSet(), animations);
        QCOMPARE(state.fontKerning(), kerning);
    }

    // 2. Arbitrary ECM layout: swapChars remaps charCycles AND all 4 banks of _charColors/_charMaterials.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            { 0U, 3U, static_cast<uint16_t>(0x40U | 3U), 7U }));
        state.setCharColorDirect(3, 2U);
        state.setCharColorDirect(7, 3U);
        state.setCharColorDirect(67, 4U); // bank 1, phys 3
        state.setCharColorDirect(71, 5U); // bank 1, phys 7
        state.setCharColorDirect(195, 6U); // bank 3, phys 3
        state.setCharColorDirect(199, 7U); // bank 3, phys 7
        state.setCharMaterialDirect(67, 9U);
        state.setCharMaterialDirect(71, 10U);
        state.setCharMaterialDirect(195, 11U);
        state.setCharMaterialDirect(199, 12U);
        vchar64::AnimationSet animations;
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("EcmCycle"),
            static_cast<uint16_t>(0xC0U | 3U),
            vchar64::CycleDirection::kLeft,
            3U,
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        state.swapChars(3, 7);
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(0xC0U | 7U));
        QCOMPARE(state.charColors()[3], uint8_t { 3U });
        QCOMPARE(state.charColors()[7], uint8_t { 2U });
        QCOMPARE(state.charColors()[67], uint8_t { 5U });
        QCOMPARE(state.charColors()[71], uint8_t { 4U });
        QCOMPARE(state.charColors()[195], uint8_t { 7U });
        QCOMPARE(state.charColors()[199], uint8_t { 6U });
        QCOMPARE(state.getCharMaterial(67), uint8_t { 10U });
        QCOMPARE(state.getCharMaterial(71), uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(195), uint8_t { 12U });
        QCOMPARE(state.getCharMaterial(199), uint8_t { 11U });

        state.undo();
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(0xC0U | 3U));
        QCOMPARE(state.charColors()[67], uint8_t { 4U });
        QCOMPARE(state.charColors()[195], uint8_t { 6U });
        QCOMPARE(state.getCharMaterial(67), uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(195), uint8_t { 11U });
    }

    // 3. 1x1 Formulaic ECM: swapChars swaps all 4 banks across charColors, charMaterials, tileColors,
    //    tileTags, tileNames, fontKerning (glyphs + pairs), terrainSets, tileAnimations, and charCycles.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setMapSize(QSize(4, 1));
        state.mapPaint(QPoint(0, 0), 67, false); // bank 1, phys 3
        state.mapPaint(QPoint(1, 0), 71, false); // bank 1, phys 7
        state.mapPaint(QPoint(2, 0), 195, false); // bank 3, phys 3
        state.mapPaint(QPoint(3, 0), 199, false); // bank 3, phys 7

        state.setCharColorDirect(67, 2U);
        state.setCharColorDirect(71, 5U);
        state.setCharMaterialDirect(131, 4U); // bank 2, phys 3
        state.setCharMaterialDirect(135, 9U); // bank 2, phys 7
        state.setTileColorDirect(67, 11U);
        state.setTileColorDirect(71, 14U);
        state.setTileTagDirect(195, 31U);
        state.setTileTagDirect(199, 42U);
        state.setTileNameDirect(67, QStringLiteral("Bank1A"));
        state.setTileNameDirect(71, QStringLiteral("Bank1B"));

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.resize(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[67] = vchar64::GlyphSpacingMetric { 1, 5U, U'X' };
        kerning.glyphs[71] = vchar64::GlyphSpacingMetric { 2, 6U, U'Y' };
        kerning.pairs.push_back(vchar64::KerningPair { 67U, 199U, -2 });
        kerning.normalize(256, 8);
        state.setFontKerningDirect(kerning);

        vchar64::TerrainSet terrain;
        terrain.name = QStringLiteral("EcmBank1");
        terrain.matchType = vchar64::TerrainMatchType::kEdge4;
        terrain.emptyTile = 67U;
        terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Ice"), QColor(0, 200, 255) });
        terrain.tileMasks[195U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 0U, 0U } };
        state.setTerrainSetsDirect({ terrain });

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("EcmTileAnim"),
            67U,
            { { 67U, 4U }, { 199U, 4U } },
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        state.swapChars(3, 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 71);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 67);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 199);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 195);
        QCOMPARE(state.charColors()[67], uint8_t { 5U });
        QCOMPARE(state.charColors()[71], uint8_t { 2U });
        QCOMPARE(state.getCharMaterial(131), uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(135), uint8_t { 4U });
        QCOMPARE(state.tileColors()[67], uint8_t { 14U });
        QCOMPARE(state.tileColors()[71], uint8_t { 11U });
        QCOMPARE(state.getTileTag(195), uint8_t { 42U });
        QCOMPARE(state.getTileTag(199), uint8_t { 31U });
        QCOMPARE(state.getTileName(67), QStringLiteral("Bank1B"));
        QCOMPARE(state.getTileName(71), QStringLiteral("Bank1A"));
        QCOMPARE(state.fontKerning().glyphs[67], (vchar64::GlyphSpacingMetric { 2, 6U, U'Y' }));
        QCOMPARE(state.fontKerning().glyphs[71], (vchar64::GlyphSpacingMetric { 1, 5U, U'X' }));
        QCOMPARE(state.fontKerning().pairDelta(71U, 195U), int16_t { -2 });
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 71U });
        QVERIFY(state.terrainSets()[0].tileMasks.count(199U) == 1U);
        QVERIFY(state.terrainSets()[0].tileMasks.count(195U) == 0U);
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 71U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 195U });

        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 67);
        QCOMPARE(state.charColors()[67], uint8_t { 2U });
        QCOMPARE(state.getCharMaterial(131), uint8_t { 4U });
        QCOMPARE(state.tileColors()[67], uint8_t { 11U });
        QCOMPARE(state.getTileTag(195), uint8_t { 31U });
        QCOMPARE(state.getTileName(67), QStringLiteral("Bank1A"));
        QCOMPARE(state.fontKerning(), kerning);
        QCOMPARE(state.terrainSets(), std::vector<vchar64::TerrainSet> { terrain });
        QCOMPARE(state.animationSet(), animations);
    }
}

void TestStateAndCommands::testTileInsertRemoveTerrainAndAnimationRemapUndo()
{
    State state;
    QVERIFY(state.setTileTableDirect(
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 6 },
        { 0U, 1U, 2U, 3U, 4U, 5U }));

    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("Walls");
    terrain.matchType = vchar64::TerrainMatchType::kEdge4;
    terrain.emptyTile = 4U;
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Stone"), QColor(90, 90, 90) });
    terrain.tileMasks[1U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 0U, 0U } };
    terrain.tileMasks[2U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 0U } };
    terrain.tileMasks[3U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 1U, 0U } };
    state.setTerrainSetsDirect({ terrain });

    vchar64::AnimationSet animations;
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("KeepAndShift"),
        3U,
        { { 3U, 4U }, { 2U, 5U }, { 5U, 6U } },
        false });
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("DeletedSource"),
        2U,
        { { 2U, 4U }, { 1U, 4U } },
        false });
    state.setAnimationSetDirect(animations);
    state.clearUndoStack();

    // 1. Duplicate tile 1 -> inserts at index 2, shifting >= 2 up by 1.
    QSignalSpy terrain_spy(&state, &State::terrainSetsUpdated);
    QSignalSpy anim_spy(&state, &State::animationsUpdated);
    state.tileDuplicate(1);

    QCOMPARE(state.maxTiles(), 7);
    QVERIFY(terrain_spy.count() >= 1);
    QVERIFY(anim_spy.count() >= 1);
    QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 5U });
    QVERIFY(state.terrainSets()[0].tileMasks.count(1U) == 1U);
    QVERIFY(state.terrainSets()[0].tileMasks.count(2U) == 0U);
    QVERIFY(state.terrainSets()[0].tileMasks.count(3U) == 1U);
    QVERIFY(state.terrainSets()[0].tileMasks.count(4U) == 1U);
    QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 4U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 4U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 3U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[2].tileIndex, uint16_t { 6U });
    QCOMPARE(state.animationSet().tileAnimations[1].sourceTile, uint16_t { 3U });

    // Undo duplicate restores exact original terrains & animations.
    state.undo();
    QCOMPARE(state.maxTiles(), 6);
    QCOMPARE(state.terrainSets(), std::vector<vchar64::TerrainSet> { terrain });
    QCOMPARE(state.animationSet(), animations);

    // Redo duplicate re-applies exact shifts.
    state.redo();
    QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 5U });
    QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 4U });
    state.undo();

    // 2. Delete tile 2 -> drops tile 2's terrain mask & DeletedSource anim & frame 2, shifts > 2 down by 1.
    terrain_spy.clear();
    anim_spy.clear();
    state.tileDelete(2);

    QCOMPARE(state.maxTiles(), 5);
    QVERIFY(terrain_spy.count() >= 1);
    QVERIFY(anim_spy.count() >= 1);
    QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 3U });
    QVERIFY(state.terrainSets()[0].tileMasks.count(1U) == 1U);
    QVERIFY(state.terrainSets()[0].tileMasks.count(2U) == 1U); // Former tile 3 shifted to 2.
    QCOMPARE(state.terrainSets()[0].tileMasks.at(2U).edgeBitmask(), uint8_t { 4U });
    QVERIFY(state.terrainSets()[0].tileMasks.count(3U) == 0U);

    QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 2U });
    QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 4U });

    // Undo delete restores deleted animation, dropped frame, and deleted terrain mask losslessly!
    state.undo();
    QCOMPARE(state.maxTiles(), 6);
    QCOMPARE(state.terrainSets(), std::vector<vchar64::TerrainSet> { terrain });
    QCOMPARE(state.animationSet(), animations);

    // Redo delete re-applies cleanly.
    state.redo();
    QCOMPARE(state.maxTiles(), 5);
    QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
}

void TestStateAndCommands::testHardwarePlatformAndKeyMapUndoKeyboardMapping()
{
    // 1. B-03: C64 -> Atari -> C64 symmetrically restores KEYBOARD_MAPPING_C64.
    {
        State state;
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        state.setHardwarePlatform(vchar64::HardwarePlatform::kAtari8BitAntic);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

        state.setHardwarePlatform(vchar64::HardwarePlatform::kC64VicII);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);

        // Undo back to Atari, then undo back to original C64.
        state.undo();
        QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        state.undo();
        QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kC64VicII);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    }

    // 2. B-03: Non-default prior keyboardMapping (Atari .fnt on C64 platform) restores on undo().
    {
        State state;
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);
        state.clearUndoStack();

        state.setHardwarePlatform(vchar64::HardwarePlatform::kC16Plus4Ted);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);

        state.undo();
        QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kC64VicII);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
    }

    // 3. B-07: SetKeyMapConfigCommand::undo() restores prior _keyboardMapping across presets.
    {
        State state;
        vchar64::KeyMapConfig lower_cfg;
        lower_cfg.preset = vchar64::KeyMapPreset::kC64LowerScreen;
        state.setKeyMapConfigDirect(lower_cfg);
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
        state.clearUndoStack();

        vchar64::KeyMapConfig atari_cfg;
        atari_cfg.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        state.setKeyMapConfig(atari_cfg);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

        state.undo();
        QCOMPARE(state.keyMapConfig().preset, vchar64::KeyMapPreset::kC64LowerScreen);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);

        // Also verify Atari .fnt (kC64UpperScreen + KEYBOARD_MAPPING_ATARI8) -> kC64LowerScreen -> undo().
        State fnt_state;
        fnt_state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);
        fnt_state.clearUndoStack();
        fnt_state.setKeyMapConfig(lower_cfg);
        fnt_state.undo();
        QCOMPARE(fnt_state.keyMapConfig().preset, vchar64::KeyMapPreset::kC64UpperScreen);
        QCOMPARE(fnt_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
    }
}

void TestStateAndCommands::testCropMapCrossMapUndoRedoPinning()
{
    State state;
    state.setMapSize(QSize(8, 8));
    state.mapPaint(QPoint(2, 3), 11, false);
    state.mapAdd();
    state.setActiveMapSize(QSize(12, 6)); // Map 1 (heterogeneous!)
    QCOMPARE(state.getMapIndex(), 1);
    state.mapPaint(QPoint(10, 4), 27, false);
    state.setMapIndex(0);
    state.clearUndoStack();

    const State::MapBuffer original_map1 = state.mapAt(1);
    const QSize original_map1_size = state.getMapSize(1);

    // Crop Map 0 to (1, 2, 4x4); (2, 3) shifts to (1, 1).
    state.mapCrop(QRect(1, 2, 4, 4));
    QCOMPARE(state.getMapSize(0), QSize(4, 4));
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 11);
    QCOMPARE(state.getMapSize(1), original_map1_size);
    QCOMPARE(state.mapAt(1), original_map1);

    // Switch to Map 1 (non-undoable!), undo, then redo: Map 0 must be targeted, never Map 1!
    state.setMapIndex(1);
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getMapSize(0), QSize(8, 8));
    QCOMPARE(state.getMapSize(1), original_map1_size);
    QCOMPARE(state.mapAt(1), original_map1);

    state.setMapIndex(1);
    state.redo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.getMapSize(0), QSize(4, 4));
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 11);
    QCOMPARE(state.getMapSize(1), original_map1_size);
    QCOMPARE(state.mapAt(1), original_map1);
}

void TestStateAndCommands::testTileTransformAndPaintCommandsDeterministicRedo()
{
    // Helper creating a Multicolor 2x1 PER_CHAR_DEF document where char 0 is
    // Hi-Res (color 1) and char 1 is Multicolor (color 9), so switching
    // non-undoable `_charIndex` between 0 and 1 flips `shouldBeDisplayedInMulticolor2(0)`.
    auto make_mixed_2x1_state = [](State& state) {
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setCharColorDirect(0, 1U); // Hi-Res (< 8)
        state.setCharColorDirect(1, 9U); // Multicolor (>= 8)
        State::CharsetBuffer charset = state.charset();
        charset[0] = 0xB4U; // 10110100
        charset[1] = 0x4EU; // 01001110
        charset[8] = 0xC6U; // 11000110
        charset[9] = 0x29U; // 00101001
        state.setCharsetBytes(charset.data(), charset.size());
        state.setTileIndex(0);
        state.setCharIndex(0); // Lead char 0 -> Hi-Res (1bpp)
        state.clearUndoStack();
    };

    // 1. B-09: ShiftLeftTileCommand & ShiftRightTileCommand replay exact 1bpp shift even after focus changes to Multicolor char 1.
    for (const bool shift_left : { true, false }) {
        State state;
        make_mixed_2x1_state(state);
        const State::CharsetBuffer before_charset = state.charset();
        if (shift_left) {
            state.tileShiftLeft(0);
        } else {
            state.tileShiftRight(0);
        }
        const State::CharsetBuffer expected_after = state.charset();
        QVERIFY(expected_after != before_charset);

        state.undo();
        QCOMPARE(state.charset(), before_charset);

        // Non-undoable focus switch to Multicolor sub-char 1!
        state.setCharIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
        state.redo();
        QCOMPARE(state.charset(), expected_after);
    }

    // Helper creating a Multicolor 1x1 FOREGROUND_COLOR_GLOBAL document where
    // Map 0 uses fg=1 (Hi-Res 1bpp) and Map 1 uses a MapColorOverride with fg=10
    // (Multicolor 2bpp), so switching non-undoable `_mapIndex` flips BOTH
    // `shouldBeDisplayedInMulticolor2(0)` and `shouldBeDisplayedInMulticolorForChar(0)`.
    auto make_global_override_1x1_state = [](State& state, uint8_t row0_byte, bool barrier_rows = false) {
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // Map 0: Hi-Res (< 8)
        state.mapAdd(); // Map 1
        State::MapColorOverride mc_override;
        mc_override.enabled = true;
        mc_override.penColors[State::PEN_FOREGROUND] = 10U; // Map 1: Multicolor (>= 8)
        state.setMapColorOverrideDirect(1, mc_override);
        state.setMapIndex(0);
        State::CharsetBuffer charset = state.charset();
        charset[0] = row0_byte;
        if (barrier_rows) {
            std::fill_n(charset.data() + 1U, 7U, uint8_t { 0xFFU });
        }
        state.setCharsetBytes(charset.data(), charset.size());
        state.clearUndoStack();
        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
        QVERIFY(!state.shouldBeDisplayedInMulticolorForChar(0));
    };

    // 2. B-10: FlipTileHCommand, FloodFillTileCommand, ReflectTileHCommand, SwapPensCommand,
    //    and merged PaintTileCommand must replay captured 1bpp output even after Map 1's
    //    MapColorOverride flips shouldBeDisplayedInMulticolorForChar(0) to true (2bpp)!
    {
        State state;
        make_global_override_1x1_state(state, 0xB4U); // 1bpp flip -> 0x2D; 2bpp flip -> 0x1E
        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0], uint8_t { 0x2DU });
        state.undo();
        QCOMPARE(state.charset()[0], uint8_t { 0xB4U });
        state.setMapIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolorForChar(0));
        state.redo();
        QCOMPARE(state.charset()[0], uint8_t { 0x2DU });
    }
    {
        State state;
        make_global_override_1x1_state(state, 0x10U, /*barrier_rows=*/true); // 1bpp fill@(0,0) -> 0xF0; 2bpp -> 0xD0
        state.tileFloodFill(0, QPoint(0, 0), State::PEN_FOREGROUND);
        QCOMPARE(state.charset()[0], uint8_t { 0xF0U });
        state.undo();
        QCOMPARE(state.charset()[0], uint8_t { 0x10U });
        state.setMapIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolorForChar(0));
        state.redo();
        QCOMPARE(state.charset()[0], uint8_t { 0xF0U });
    }
    {
        State state;
        make_global_override_1x1_state(state, 0xB0U); // 1bpp reflect -> 0xBD; 2bpp reflect -> 0xBE
        state.tileReflectHorizontally(0);
        QCOMPARE(state.charset()[0], uint8_t { 0xBDU });
        state.undo();
        QCOMPARE(state.charset()[0], uint8_t { 0xB0U });
        state.setMapIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolorForChar(0));
        state.redo();
        QCOMPARE(state.charset()[0], uint8_t { 0xBDU });
    }
    {
        State state;
        make_global_override_1x1_state(state, 0xB4U); // 1bpp swap BG<->FG -> 0x4B; 2bpp -> 0x87
        state.tileSwapPens(0, State::PEN_BACKGROUND, State::PEN_FOREGROUND);
        QCOMPARE(state.charset()[0], uint8_t { 0x4BU });
        state.undo();
        QCOMPARE(state.charset()[0], uint8_t { 0xB4U });
        state.setMapIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolorForChar(0));
        state.redo();
        QCOMPARE(state.charset()[0], uint8_t { 0x4BU });
    }
    {
        State state;
        make_global_override_1x1_state(state, 0x00U);
        // Two merged 1bpp drag-paint strokes at x=0 and x=3 on row 2:
        // 1bpp writes 0x90 (bits 7 & 4), whereas 2bpp would write 0xF0 (pairs 0 & 1)!
        state.tilePaint(0, QPoint(0, 2), State::PEN_FOREGROUND, true);
        state.tilePaint(0, QPoint(3, 2), State::PEN_FOREGROUND, true);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charset()[2], uint8_t { 0x90U });
        state.undo();
        QCOMPARE(state.charset()[2], uint8_t { 0x00U });
        state.setMapIndex(1);
        QVERIFY(state.shouldBeDisplayedInMulticolorForChar(0));
        state.redo();
        QCOMPARE(state.charset()[2], uint8_t { 0x90U });
    }

    // 3. B-10: RotateTileCommand::redo() must NOT silently no-op when MapColorOverride flips multicolor across tabs.
    {
        State state;
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // Map 0: Hi-Res (< 8) -> canRotateTile() == true
        state.mapAdd(); // Map 1
        State::MapColorOverride mc_override;
        mc_override.enabled = true;
        mc_override.penColors[State::PEN_FOREGROUND] = 10U; // Map 1: Multicolor (>= 8) -> canRotateTile() == false
        state.setMapColorOverrideDirect(1, mc_override);
        state.setMapIndex(0);

        State::CharsetBuffer charset = state.charset();
        charset[0] = 0xE0U; // Top row bits set -> rotation changes bytes clearly.
        state.setCharsetBytes(charset.data(), charset.size());
        state.clearUndoStack();

        QVERIFY(state.canRotateTile(0));
        state.tileRotate(0);
        const State::CharsetBuffer expected_rotated = state.charset();
        QVERIFY(expected_rotated != charset);

        state.undo();
        QCOMPARE(state.charset(), charset);

        state.setMapIndex(1); // Non-undoable tab switch makes canRotateTile(0) == false!
        QVERIFY(!state.canRotateTile(0));
        state.redo();
        QCOMPARE(state.charset(), expected_rotated);
    }
}

void TestStateAndCommands::testSetColorForPenForCharStorageAndUndoOutsidePerCharDef()
{
    // 1. Text mode under FOREGROUND_COLOR_GLOBAL: setColorForPenForChar reads & restores _charColors directly.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 5U);
        state.setCharColorDirect(2, 3U);
        state.clearUndoStack();

        // Setting char 2 to 3 (already stored) must be a no-op even though global pen is 5.
        state.setColorForPenForChar(State::PEN_FOREGROUND, 3, 2);
        QCOMPARE(state.getUndoStack()->count(), 0);

        // Setting char 2 to 5 (matches global pen, differs from _charColors[2]==3) must NOT be a no-op!
        state.setColorForPenForChar(State::PEN_FOREGROUND, 5, 2);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charColors()[2], uint8_t { 5U });

        // Undo must restore _charColors[2] == 3 (NOT global 5!).
        state.undo();
        QCOMPARE(state.charColors()[2], uint8_t { 3U });
        state.redo();
        QCOMPARE(state.charColors()[2], uint8_t { 5U });
    }

    // 2. Bitmap Multicolor under FOREGROUND_COLOR_GLOBAL: PEN_MULTICOLOR1/2 restore exact _charScreenColors nibbles.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 14U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 12U);
        state.setCharScreenColorDirect(4, 0x27U); // hi=2, lo=7
        state.clearUndoStack();

        state.setColorForPenForChar(State::PEN_MULTICOLOR1, 14, 4);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getScreenColorForChar(4), uint8_t { 0xE7U });

        state.setColorForPenForChar(State::PEN_MULTICOLOR2, 12, 4);
        QCOMPARE(state.getUndoStack()->count(), 2);
        QCOMPARE(state.getScreenColorForChar(4), uint8_t { 0xECU });

        state.undo();
        QCOMPARE(state.getScreenColorForChar(4), uint8_t { 0xE7U });
        state.undo();
        QCOMPARE(state.getScreenColorForChar(4), uint8_t { 0x27U });
    }
}

void TestStateAndCommands::testWave3BitmapToTextCleanupNoexceptRelayAndUtilities()
{
    // 1. Invalid CharacterMode must not push a no-op undo command onto QUndoStack.
    {
        State state;
        state.clearUndoStack();
        state.setCharacterMode(static_cast<State::CharacterMode>(5));
        QCOMPARE(state.getUndoStack()->count(), 0);
        QVERIFY(state.getUndoStack()->isClean());
    }

    // 2. Bitmap -> Text transition clamps terrain sets & animation set, emits all affected
    //    metadata signals, and restores them losslessly on undo().
    {
        State state;
        const int bitmap_chars = 1200;
        const int bitmap_tiles = 1200;
        State::CharsetBuffer bitmap_charset(static_cast<size_t>(bitmap_chars) * 8U, uint8_t { 0xAAU });
        State::TileColorsBuffer bitmap_tile_colors(static_cast<size_t>(bitmap_tiles), uint8_t { 3U });
        State::TileScreenColorsBuffer bitmap_tile_screen(static_cast<size_t>(bitmap_tiles), uint8_t { 0x62U });
        std::vector<uint16_t> bitmap_table(static_cast<size_t>(bitmap_tiles));
        for (int i = 0; i < bitmap_tiles; ++i) {
            bitmap_table[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        State::TileProperties bitmap_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, bitmap_tiles };
        QVERIFY(state.assignImportedBuffers(
            bitmap_charset,
            bitmap_tile_colors,
            QSize(4, 2),
            std::vector<State::MapBuffer> { State::MapBuffer(8U, uint16_t { 1100U }) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(8U, uint8_t { 2U }) },
            bitmap_props,
            bitmap_table,
            State::CHARACTER_MODE_BITMAP_HIRES,
            bitmap_tile_screen,
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(8U, uint8_t { 0x51U }) }));

        state.setCharColorDirect(500, 7U);
        state.setCharMaterialDirect(500, 3U);
        state.setTileTagDirect(1100, 9U);
        state.setTileNameDirect(1100, QStringLiteral("HighTile"));

        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("Cave");
        terrain_set.emptyTile = 1150U;
        terrain_set.tileMasks[1100U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        terrain_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } };
        state.setTerrainSetsDirect({ terrain_set });

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(
            vchar64::TileAnimation { QStringLiteral("HighAnim"), 1100U, { { 1100U, 4U }, { 1101U, 4U } }, false });
        animations.tileAnimations.push_back(
            vchar64::TileAnimation { QStringLiteral("MixedAnim"), 5U, { { 5U, 4U }, { 1150U, 4U } }, false });
        animations.charCycles.push_back(
            vchar64::CharCycleAnimation { QStringLiteral("HighCycle"), 600U, vchar64::CycleDirection::kLeft, 2U, false });
        animations.charCycles.push_back(
            vchar64::CharCycleAnimation { QStringLiteral("LowCycle"), 42U, vchar64::CycleDirection::kDown, 2U, false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        QSignalSpy char_color_spy(&state, &State::charColorUpdated);
        QSignalSpy char_material_spy(&state, &State::charMaterialUpdated);
        QSignalSpy tile_tag_spy(&state, &State::tileTagUpdated);
        QSignalSpy tile_name_spy(&state, &State::tileNameUpdated);
        QSignalSpy terrain_spy(&state, &State::terrainSetsUpdated);
        QSignalSpy anim_spy(&state, &State::animationsUpdated);

        state.setCharacterMode(State::CHARACTER_MODE_HIRES);

        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
        QCOMPARE(state.activeCharCount(), 256);
        QVERIFY(state.charScreenColors().empty());
        QVERIFY(char_color_spy.count() >= 1);
        QVERIFY(char_material_spy.count() >= 1);
        QVERIFY(tile_tag_spy.count() >= 1);
        QVERIFY(tile_name_spy.count() >= 1);
        QVERIFY(terrain_spy.count() >= 1);
        QVERIFY(anim_spy.count() >= 1);

        // High tile terrain references (> 1023) must be clamped/dropped.
        QCOMPARE(state.terrainSets().size(), size_t { 1U });
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 0U });
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), size_t { 1U });
        QVERIFY(state.terrainSets()[0].tileMasks.contains(10U));
        QVERIFY(!state.terrainSets()[0].tileMasks.contains(1100U));

        // High tile animation (>= 1024), high frame (>= 1024), and high char cycle (>= 256) dropped.
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 5U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 5U });
        QCOMPARE(state.animationSet().charCycles.size(), size_t { 1U });
        QCOMPARE(state.animationSet().charCycles[0].charIndex, uint16_t { 42U });

        // Undo restores full Bitmap mode, terrains, and animations losslessly.
        state.undo();
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.maxTiles(), bitmap_tiles);
        QCOMPARE(state.terrainSets().size(), size_t { 1U });
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 1150U });
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), size_t { 2U });
        QCOMPARE(state.animationSet(), animations);
    }

    // 3. State::entityLayer() out-of-range returns member empty layer without leaking,
    //    State::countCharUsagesAcrossMaps() counts accurately via stack bitset, and
    //    MaterialPalette::isDefault() stays zero-allocation accurate.
    {
        State state(QString(), QSize(4, 2));
        QVERIFY(state.entityLayer(99).isEmpty());
        QVERIFY(state.entityLayer(-2).isEmpty());
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        QVERIFY(state.setTileTableDirect(
            { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            { 1U, 2U, 3U, 1U, 4U, 5U, 6U, 7U }));
        QVERIFY(state.replaceMap(QSize(4, 2), State::MapBuffer { 0U, 1U, 2U, 0U, 3U, 1U, 2U, 2U }));
        // Char 1 is in tiles 0 and 1; map has 2 occurrences of tile 0 and 2 of tile 1 -> 4 usages.
        QCOMPARE(state.countCharUsagesAcrossMaps(1), 4);
        QCOMPARE(state.countCharUsagesAcrossMaps(4), 3);
        QCOMPARE(state.countCharUsagesAcrossMaps(99), 0);

        vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
        QVERIFY(palette.isDefault());
        palette.entries[1].name = QStringLiteral("CustomSolid");
        QVERIFY(!palette.isDefault());
        palette = vchar64::MaterialPalette::makeDefault();
        palette.entries[2].color = QColor(1, 2, 3, 255);
        QVERIFY(!palette.isDefault());
    }

    // 4. ActiveDocumentRelay forwards State::fontKerningUpdated().
    {
        State state;
        ActiveDocumentRelay relay;
        QSignalSpy kerning_spy(&relay, &ActiveDocumentRelay::fontKerningUpdated);
        relay.setActiveState(&state);

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.defaultTrackingPx = 2U;
        state.setFontKerning(kerning);
        QCOMPARE(kerning_spy.count(), 1);

        relay.setActiveState(nullptr);
        kerning.defaultTrackingPx = 3U;
        state.setFontKerning(kerning);
        QCOMPARE(kerning_spy.count(), 1);
    }

    // 5. SanitizePrintableAsciiName is strictly idempotent across truncation-boundary spaces.
    {
        const QString once = vchar64::SanitizePrintableAsciiName(QStringLiteral("Wall Tile"), 5);
        const QString twice = vchar64::SanitizePrintableAsciiName(once, 5);
        QCOMPARE(once, QStringLiteral("Wall"));
        QCOMPARE(twice, once);

        const QString spaced_once = vchar64::SanitizePrintableAsciiName(QStringLiteral("AB   CD"), 5);
        QCOMPARE(spaced_once, QStringLiteral("AB"));
        QCOMPARE(vchar64::SanitizePrintableAsciiName(spaced_once, 5), spaced_once);
    }

    // 6. Palette::parseVpl accepts tab-delimited RGB lines and Palette::loadVplFile rejects >64 KiB files.
    {
        QByteArray tab_vpl;
        tab_vpl.append("# Tab-delimited VICE palette\n");
        for (int i = 0; i < Palette::kColorCount; ++i) {
            tab_vpl.append(
                QStringLiteral("%1\t%2\t\t%3\n")
                    .arg(i * 10, 2, 16, QLatin1Char('0'))
                    .arg(i * 12, 2, 16, QLatin1Char('0'))
                    .arg(i * 14, 2, 16, QLatin1Char('0'))
                    .toLatin1());
        }
        std::array<QColor, Palette::kColorCount> parsed { };
        QString error;
        QVERIFY2(Palette::parseVpl(tab_vpl, &parsed, &error), qPrintable(error));
        QCOMPARE(parsed[5], QColor(50, 60, 70));

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString huge_vpl_path = temp_dir.filePath(QStringLiteral("huge.vpl"));
        QFile huge_file(huge_vpl_path);
        QVERIFY(huge_file.open(QIODevice::WriteOnly));
        huge_file.write(tab_vpl);
        huge_file.write(QByteArray(70 * 1024, ' '));
        huge_file.close();

        QString huge_error;
        QVERIFY(!Palette::loadVplFile(huge_vpl_path, &huge_error));
        QVERIFY(!huge_error.isEmpty());
    }
}

void TestStateAndCommands::testPonytailAuditWave2StateFixes()
{
    // 1. Finding 6: ECM charInsertAt / charDeleteAt shift banks 1..3 charColors,
    //    charMaterials, and 1x1 Formulaic tile metadata across all four banks.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.setTilePropertiesDirect({ QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        // Bank 1 (offset 64), physical char 3 -> logical index 67.
        state.setColorForPenForChar(State::PEN_FOREGROUND, 5, 67);
        state.setCharMaterial(67, 9U);
        state.setColorForPen(State::PEN_FOREGROUND, 11, 67);
        state.setTileTag(67, 0x42U);
        state.setTileName(67, QStringLiteral("Bank1Glyph"));
        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("EcmTerrain");
        terrain_set.emptyTile = 67U;
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Floor"), QColor(Qt::green) });
        terrain_set.tileMasks[67U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state.setTerrainSetsDirect({ terrain_set });
        state.clearUndoStack();

        state.charInsertAt(2);
        QCOMPARE(state.charColors()[68], uint8_t { 5U });
        QCOMPARE(state.charMaterials()[68], uint8_t { 9U });
        QCOMPARE(state.tileColors()[68], uint8_t { 11U });
        QCOMPARE(state.getTileTag(68), uint8_t { 0x42U });
        QCOMPARE(state.getTileName(68), QStringLiteral("Bank1Glyph"));
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 68U });
        QVERIFY(state.terrainSets()[0].tileMasks.contains(68U));

        state.undo();
        QCOMPARE(state.charColors()[67], uint8_t { 5U });
        QCOMPARE(state.charMaterials()[67], uint8_t { 9U });
        QCOMPARE(state.tileColors()[67], uint8_t { 11U });
        QCOMPARE(state.getTileTag(67), uint8_t { 0x42U });
        QCOMPARE(state.getTileName(67), QStringLiteral("Bank1Glyph"));
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 67U });

        state.charDeleteAt(2);
        QCOMPARE(state.charColors()[66], uint8_t { 5U });
        QCOMPARE(state.charMaterials()[66], uint8_t { 9U });
        QCOMPARE(state.tileColors()[66], uint8_t { 11U });
        QCOMPARE(state.getTileTag(66), uint8_t { 0x42U });
        QCOMPARE(state.getTileName(66), QStringLiteral("Bank1Glyph"));
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 66U });
    }

    // 2. Finding 7: Arbitrary PER_TILE horizontal flip and pen swap use the
    //    target tile's multicolor flag even when a lower-numbered Hi-Res tile
    //    shares the same physical character.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.setTileTableDirect(
            { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            { 5U, 5U }));
        state.setColorForPen(State::PEN_FOREGROUND, 1, 0); // Tile 0: Hi-Res (color < 8)
        state.setColorForPen(State::PEN_FOREGROUND, 9, 1); // Tile 1: Multicolor (color >= 8)

        State::CharsetBuffer charset = state.charset();
        std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0U });
        charset[5U * 8U + 0U] = 0x40U; // 01 00 00 00 (leftmost 2bpp pair = MC1)
        state.setCharsetBytes(charset.data(), charset.size());
        state.clearUndoStack();

        // Flipping Tile 1 (Multicolor) reverses 2-bit pairs -> 00 00 00 01 (0x01), NOT 1bpp 0x02.
        state.tileFlipHorizontally(1);
        QCOMPARE(state.charset()[5U * 8U + 0U], uint8_t { 0x01U });
        state.undo();
        QCOMPARE(state.charset()[5U * 8U + 0U], uint8_t { 0x40U });

        // Swapping MC1 (01) <-> FG (11) on Tile 1 transforms 0x40 -> 0xC0 (NOT ~0x40 = 0xBF).
        state.tileSwapPens(1, State::PEN_MULTICOLOR1, State::PEN_FOREGROUND);
        QCOMPARE(state.charset()[5U * 8U + 0U], uint8_t { 0xC0U });
        state.undo();
        QCOMPARE(state.charset()[5U * 8U + 0U], uint8_t { 0x40U });

        // No-op swap (MC1 <-> MC2 on Hi-Res Tile 0) must not push a dirty undo command.
        const int undo_before = state.getUndoStack()->count();
        state.tileSwapPens(0, State::PEN_MULTICOLOR1, State::PEN_MULTICOLOR2);
        QCOMPARE(state.getUndoStack()->count(), undo_before);
    }

    // 3. Finding 8: mapDuplicate() preserves MapColorOverride and MapEntityLayer across undo/redo.
    {
        State state;
        State::MapColorOverride override_colors;
        override_colors.enabled = true;
        override_colors.penColors = { 2U, 5U, 8U, 14U, 7U };
        state.setMapColorOverride(0, override_colors);

        vchar64::MapEntityLayer layer;
        vchar64::MapEntity enemy;
        enemy.x = 4U;
        enemy.y = 6U;
        enemy.typeId = 1U;
        layer.entities.push_back(enemy);
        vchar64::MapTriggerZone zone;
        zone.x = 2U;
        zone.y = 3U;
        zone.width = 5U;
        zone.height = 4U;
        zone.tag = 7U;
        zone.name = QStringLiteral("BossRoom");
        layer.zones.push_back(zone);
        state.setMapEntityLayer(0, layer);
        state.clearUndoStack();

        state.mapDuplicate();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapIndex(), 1);
        QCOMPARE(state.mapColorOverride(1), override_colors);
        QCOMPARE(state.entityLayer(1).entities.size(), size_t { 1U });
        QCOMPARE(state.entityLayer(1).zones.size(), size_t { 1U });
        QCOMPARE(state.entityLayer(1).zones[0].name, QStringLiteral("BossRoom"));

        state.undo();
        QCOMPARE(state.getMapCount(), 1);
        state.redo();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapColorOverride(1), override_colors);
        QCOMPARE(state.entityLayer(1).entities.size(), size_t { 1U });
        QCOMPARE(state.entityLayer(1).zones.size(), size_t { 1U });
    }

    // 4. Finding 10: Shrinking maxTiles() via setTileProperties() clamps
    //    _terrainSets and _animationSet, and undo() restores both losslessly.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 200 }));

        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("Cave");
        terrain_set.emptyTile = 150U;
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(Qt::gray) });
        terrain_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 0U, 0U } };
        terrain_set.tileMasks[150U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state.setTerrainSetsDirect({ terrain_set });

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Water"),
            2U,
            { { 2U, 4U }, { 150U, 4U } },
            false });
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("FarTile"),
            150U,
            { { 150U, 4U } },
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        state.setTileProperties({ QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 50 });
        QCOMPARE(state.maxTiles(), 50);
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 0U });
        QVERIFY(state.terrainSets()[0].tileMasks.contains(10U));
        QVERIFY(!state.terrainSets()[0].tileMasks.contains(150U));
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 1U });

        state.undo();
        QCOMPARE(state.maxTiles(), 200);
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 150U });
        QVERIFY(state.terrainSets()[0].tileMasks.contains(150U));
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
    }
}

void TestStateAndCommands::testPerRoomColorOverridesUndoAndMapLifecycle()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setMapSize(QSize(20, 12));
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 11U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 12U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 9U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(10, 6);
    grid.showRoomIndices = true;
    state.setRoomGridDirect(grid);
    state.clearUndoStack();

    QCOMPARE(state.roomCountForMap(0), 4);
    QCOMPARE(state.roomIndexForCell(QPoint(0, 0), 0), 0);
    QCOMPARE(state.roomIndexForCell(QPoint(10, 0), 0), 1);
    QCOMPARE(state.roomIndexForCell(QPoint(0, 6), 0), 2);
    QCOMPARE(state.roomIndexForCell(QPoint(19, 11), 0), 3);

    // 3-tier fallback: base pens initially.
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(15, 9), 0), uint8_t { 0U });

    // Tier 2: per-map override overrides base pens for all rooms without room overrides.
    State::MapColorOverride map_ov;
    map_ov.enabled = true;
    map_ov.penColors = { 6U, 14U, 3U, 13U, 4U };
    state.setMapColorOverride(0, map_ov);
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(0, 0), 0), uint8_t { 6U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_FOREGROUND, QPoint(15, 9), 0), uint8_t { 13U });

    // Tier 1: per-room override wins for R3 while R0 still inherits map override.
    State::RoomColorOverride room3_ov;
    room3_ov.enabled = true;
    room3_ov.penColors = { 2U, 8U, 7U, 10U, 5U };
    state.setRoomColorOverride(0, 3, room3_ov);
    QVERIFY(state.hasRoomColorOverrides(0));
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(15, 9), 0), uint8_t { 2U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_MULTICOLOR1, QPoint(15, 9), 0), uint8_t { 8U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_MULTICOLOR2, QPoint(15, 9), 0), uint8_t { 7U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_FOREGROUND, QPoint(15, 9), 0), uint8_t { 10U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND3, QPoint(15, 9), 0), uint8_t { 5U });
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(2, 2), 0), uint8_t { 6U });

    // Undo/redo restores prior room state.
    state.undo();
    QVERIFY(!state.hasRoomColorOverrides(0));
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(15, 9), 0), uint8_t { 6U });
    state.redo();
    QVERIFY(state.hasRoomColorOverrides(0));
    QCOMPARE(state.effectivePenColorForCell(State::PEN_BACKGROUND, QPoint(15, 9), 0), uint8_t { 2U });

    // Duplicate map preserves room overrides, and DeleteMapCommand undo restores them losslessly.
    state.mapDuplicate();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QVERIFY(state.hasRoomColorOverrides(1));
    QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 3, 1), uint8_t { 2U });

    state.mapDelete();
    QCOMPARE(state.getMapCount(), 1);
    state.undo();
    QCOMPARE(state.getMapCount(), 2);
    QVERIFY(state.hasRoomColorOverrides(1));
    QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 3, 1), uint8_t { 7U });

    // Clear all overrides on map 1 and verify undo restores them.
    state.clearRoomColorOverridesForMap(1);
    QVERIFY(!state.hasRoomColorOverrides(1));
    state.undo();
    QVERIFY(state.hasRoomColorOverrides(1));
}

void TestStateAndCommands::testCharsetBanksCascadeUndoBitmapFlattenAndMetadata()
{
    State state;
    state.resetCharsetBuffer();
    state.clearUndoStack();
    QVERIFY(state.supportsCharsetBanks());
    QCOMPARE(state.bankCount(), 1);
    QCOMPARE(state.activeBankIndex(), 0);

    // Paint a distinctive pattern into Bank 0 char 1.
    state.tilePaint(1, QPoint(0, 0), State::PEN_FOREGROUND, false);
    const uint8_t bank0_byte0 = state.charset()[8U];
    QCOMPARE(bank0_byte0, uint8_t { 0x80U });

    // Enable 4x2 Room Grid on a 8x2 map -> 2 rooms (R0: x=0..3, R1: x=4..7).
    state.setMapSize(QSize(8, 2));
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(4, 2);
    state.setRoomGrid(grid);

    // Duplicate Bank 0 -> Bank 1 ("Underground") and assign to Map 0, Room 1 atomically.
    const int bank1 = state.addCharsetBank(QStringLiteral("Underground"), 0, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    QCOMPARE(state.bankCount(), 2);
    QCOMPARE(state.bankName(1), QStringLiteral("Underground"));
    QCOMPARE(state.effectiveBankForRoom(0, 0), 0);
    QCOMPARE(state.effectiveBankForRoom(1, 0), 1);
    QCOMPARE(state.effectiveBankForCell(QPoint(1, 0), 0), 0);
    QCOMPARE(state.effectiveBankForCell(QPoint(5, 0), 0), 1);
    QCOMPARE(state.activeBankIndex(), 1);

    // Edit Bank 1 char 1 -> Bank 0 char 1 must stay untouched.
    state.tilePaint(1, QPoint(7, 0), State::PEN_FOREGROUND, false);
    QCOMPARE(state.getCharsetBufferForBank(1)[8U], uint8_t { 0x81U });
    QCOMPARE(state.getCharsetBufferForBank(0)[8U], uint8_t { 0x80U });

    // Switch back to Bank 0 and undo -> must auto-switch to Bank 1 and revert the pixel!
    state.setActiveBankIndex(0);
    QCOMPARE(state.activeBankIndex(), 0);
    state.undo();
    QCOMPARE(state.activeBankIndex(), 1);
    QCOMPARE(state.getCharsetBufferForBank(1)[8U], uint8_t { 0x80U });
    state.redo();
    QCOMPARE(state.activeBankIndex(), 1);
    QCOMPARE(state.getCharsetBufferForBank(1)[8U], uint8_t { 0x81U });

    // Add a blank Bank 2 ("Castle") and assign Map 1's default to Bank 2.
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);
    const int bank2 = state.addCharsetBank(QStringLiteral("Castle"), -1, nullptr, 1, -1);
    QCOMPARE(bank2, 2);
    QCOMPARE(state.bankCount(), 3);
    QCOMPARE(state.mapBankIndex(1), 2);
    QCOMPARE(state.effectiveBankForRoom(0, 1), 2);

    // Rename Bank 2 and undo/redo.
    state.renameCharsetBank(2, QStringLiteral("Dungeon"));
    QCOMPARE(state.bankName(2), QStringLiteral("Dungeon"));
    state.undo();
    QCOMPARE(state.bankName(2), QStringLiteral("Castle"));
    state.redo();
    QCOMPARE(state.bankName(2), QStringLiteral("Dungeon"));

    // Attach bank-scoped TerrainSet and TileAnimation to Bank 1.
    vchar64::TerrainSet ts;
    ts.name = QStringLiteral("CaveWalls");
    ts.bankIndex = 1;
    ts.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Rock"), QColor(Qt::gray) });
    state.setTerrainSets({ ts });
    vchar64::AnimationSet anims;
    anims.tileAnimations.push_back(
        vchar64::TileAnimation { QStringLiteral("Torch"), 1U, { { 1U, 4U }, { 2U, 4U } }, false, 1 });
    state.setAnimationSet(anims);

    // Move Bank 1 -> index 2: Room 1 on Map 0, TerrainSet, and Animation must follow to index 2!
    state.moveCharsetBank(1, 2);
    QCOMPARE(state.bankName(2), QStringLiteral("Underground"));
    QCOMPARE(state.bankName(1), QStringLiteral("Dungeon"));
    QCOMPARE(state.roomBankOverride(1, 0), 2);
    QCOMPARE(state.mapBankIndex(1), 1);
    QCOMPARE(state.terrainSets()[0].bankIndex, 2);
    QCOMPARE(state.animationSet().tileAnimations[0].bankIndex, 2);
    state.undo();
    QCOMPARE(state.roomBankOverride(1, 0), 1);
    QCOMPARE(state.mapBankIndex(1), 2);
    QCOMPARE(state.terrainSets()[0].bankIndex, 1);

    // Switch Character Mode -> Bitmap Mode on active Bank 0 preserves all 3 banks,
    // mutates only Bank 0, clears now-incompatible RBNK overrides, and undo restores cleanly!
    state.setActiveBankIndex(0);
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    QVERIFY(state.supportsCharsetBanks());
    QCOMPARE(state.bankCount(), 3);
    QCOMPARE(state.activeBankIndex(), 0);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_HIRES);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterModeForBank(2), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.roomBankOverride(1, 0), -1); // Bank 1 (Text) is incompatible with Bitmap Map 0
    state.undo();
    QVERIFY(state.supportsCharsetBanks());
    QCOMPARE(state.bankCount(), 3);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.bankName(1), QStringLiteral("Underground"));
    QCOMPARE(state.roomBankOverride(1, 0), 1);
    QCOMPARE(state.mapBankIndex(1), 2);

    // Deleting Bank 1 remaps Room 1, TerrainSet, and Animation to Bank 0; undo restores cleanly!
    QCOMPARE(state.bankReferenceCount(1), 1);
    state.deleteCharsetBank(1);
    QCOMPARE(state.bankCount(), 2);
    QCOMPARE(state.effectiveBankForRoom(1, 0), 0);
    QCOMPARE(state.mapBankIndex(1), 1); // old Bank 2 shifted to Bank 1
    QCOMPARE(state.terrainSets()[0].bankIndex, 0);
    state.undo();
    QCOMPARE(state.bankCount(), 3);
    QCOMPARE(state.roomBankOverride(1, 0), 1);
    QCOMPARE(state.mapBankIndex(1), 2);
    QCOMPARE(state.terrainSets()[0].bankIndex, 1);
}

void TestStateAndCommands::testWave1MultiBankTerrainMapEditsDuplicateAndImport()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    // Bank 0 has 4 tiles (0..3). Bank 1 (assigned to Room 1) has 20 tiles (0..19).
    const int bank1 = state.addCharsetBank(QStringLiteral("BigBank"), -1, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 20 });
    QCOMPARE(state.maxTilesForBank(0), 4);
    QCOMPARE(state.maxTilesForBank(1), 20);
    QCOMPARE(state.maxTilesAcrossBanks(), 20);

    // Keep Bank 0 (4 tiles) active so any bug clamping against active-bank `maxTiles()` triggers.
    state.setActiveBankIndex(0);
    QCOMPARE(state.maxTiles(), 4);

    // 1. Multi-bank TerrainSet clamping must use `maxTilesForBank(set.bankIndex)`.
    {
        vchar64::TerrainSet bank1_terrain;
        bank1_terrain.name = QStringLiteral("Cave");
        bank1_terrain.bankIndex = 1;
        bank1_terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Floor"), QColor(Qt::gray) });
        const vchar64::TerrainTileMask full_mask { 1U, { 1U, 1U, 1U, 1U } };
        bank1_terrain.tileMasks[15U] = full_mask; // Valid in Bank 1 (< 20), > Bank 0 (4)!
        bank1_terrain.tileMasks[25U] = full_mask; // Out of range for Bank 1 (>= 20), must be erased.

        state.setTerrainSets({ bank1_terrain });
        QCOMPARE(state.terrainSets().size(), size_t { 1U });
        QVERIFY(state.terrainSets()[0].tileMasks.count(15U) == 1U);
        QVERIFY(state.terrainSets()[0].tileMasks.count(25U) == 0U);

        state.undo();
        QVERIFY(state.terrainSets().empty());
        state.redo();
        QCOMPARE(state.terrainSets().size(), size_t { 1U });
        QVERIFY(state.terrainSets()[0].tileMasks.count(15U) == 1U);

        // Direct setter also clamps against `set.bankIndex`, not active Bank 0.
        state.setTerrainSetsDirect({ bank1_terrain });
        QVERIFY(state.terrainSets()[0].tileMasks.count(15U) == 1U);
        QVERIFY(state.terrainSets()[0].tileMasks.count(25U) == 0U);
    }

    // 2. Per-cell bank clamping across PaintMapCommand, mapPaintCells, mapFill,
    //    mapFillRect, mapFillRectIncremental, mapClear, and paste.
    {
        // PaintMapCommand via mapPaint: Room 1 accepts tile 15, Room 0 clamps to 3.
        state.mapPaint(QPoint(2, 0), 15, false);
        state.mapPaint(QPoint(0, 0), 15, false);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 15);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);

        // mapPaintCells -> _applyMapCellEdits.
        std::vector<State::MapCellEdit> edits;
        edits.push_back(State::MapCellEdit { QPoint(3, 0), uint16_t { 14U }, false, 0U, false, 0U });
        edits.push_back(State::MapCellEdit { QPoint(1, 0), uint16_t { 14U }, false, 0U, false, 0U });
        state.mapPaintCells(edits, false, QStringLiteral("Multi-bank stamp"));
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 14);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 3);

        // mapFill starting in Room 1 on empty row y=1 (tile 0 -> tile 16 across both rooms):
        // Room 1 cells get 16, spilled Room 0 cells clamp to 3.
        state.mapFill(QPoint(2, 1), 16);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 16);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 1)), 16);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 3);

        // mapFillRect across both rooms with tile 17: Room 0 -> 3, Room 1 -> 17.
        state.mapFillRect(QRect(0, 0, 4, 2), 17);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 17);
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 15);

        // mapFillRectIncremental in Room 1 starting at 18: cells wrap mod 20 (18, 19), not mod 4.
        state.mapFillRectIncremental(QRect(2, 0, 2, 1), 18);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 18);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 19);

        // mapClear(12): Room 0 -> 3, Room 1 -> 12.
        state.mapClear(12);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 12);
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 18);

        // _pasteMap via state.paste() with tile 15 across Room 0 and Room 1 while Bank 0 is active.
        ClipboardPayload paste_payload { };
        paste_payload.offset = 0;
        paste_payload.blockSize = 4;
        paste_payload.count = 1;
        paste_payload.skip = 0;
        paste_payload.type = State::CopyRange::MAP;
        paste_payload.mapCells = State::MapBuffer { 15U, 15U, 15U, 15U };
        state.paste(0, paste_payload);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 15);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 15);
    }

    // 3. mapDuplicate() preserves mapBankIndex & roomBankOverrides, and
    //    addImportedMap() binds the imported map to the active bank (with Undo/Redo).
    {
        const int bank2 = state.addCharsetBank(QStringLiteral("Bank2"), -1, nullptr, -1, -1);
        QCOMPARE(bank2, 2);
        state.setMapBankIndex(0, 1);
        state.setRoomBankOverride(0, 1, 2);
        state.setMapIndex(0);

        state.mapDuplicate();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapIndex(), 1);
        QCOMPARE(state.mapBankIndex(1), 1);
        QCOMPARE(state.roomBankOverride(1, 1), 2);
        state.undo();
        QCOMPARE(state.getMapCount(), 1);
        state.redo();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapBankIndex(1), 1);
        QCOMPARE(state.roomBankOverride(1, 1), 2);

        // Switch to Bank 1 (20 tiles) and import a map with tiles 15..18.
        state.setActiveBankIndex(1);
        State::MapBuffer imported_cells = { 15U, 16U, 17U, 18U };
        state.addImportedMap(QSize(2, 2), imported_cells, { }, { }, QStringLiteral("ImportedBank1"));
        QCOMPARE(state.getMapCount(), 3);
        QCOMPARE(state.mapBankIndex(2), 1);
        QCOMPARE(state.getTileIndexFromMap(2, QPoint(0, 0)), 15);
        QCOMPARE(state.getTileIndexFromMap(2, QPoint(1, 1)), 18);
        state.undo();
        QCOMPARE(state.getMapCount(), 2);
        state.redo();
        QCOMPARE(state.getMapCount(), 3);
        QCOMPARE(state.mapBankIndex(2), 1);
        QCOMPARE(state.getTileIndexFromMap(2, QPoint(1, 1)), 18);
    }
}

void TestStateAndCommands::testWave2BitmapFlattenSwapTilesRoomColorTransformsAndPngPaths()
{
    // 1. Multi-bank Character <-> Bitmap preserves all banks, scopes screen-color
    //    plane allocation and Bitmap -> Text clamping strictly to the active bank,
    //    and restores everything losslessly on Undo.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setMapSize(QSize(4, 2));
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
        const int bank1 = state.addCharsetBank(QStringLiteral("BigBank"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 80 });
        QCOMPARE(state.maxTilesForBank(0), 16);
        QCOMPARE(state.maxTilesForBank(1), 80);

        state.setMapBankIndex(0, 1);
        state.mapPaint(QPoint(0, 0), 70, false);
        state.setTileIndex(50);

        vchar64::TerrainSet bank1_terrain;
        bank1_terrain.name = QStringLiteral("Bank1Terrain");
        bank1_terrain.bankIndex = 1;
        bank1_terrain.emptyTile = 60U;
        bank1_terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(Qt::white) });
        bank1_terrain.tileMasks[60U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state.setTerrainSets({ bank1_terrain });

        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation bank1_anim_oob_source;
        bank1_anim_oob_source.bankIndex = 1;
        bank1_anim_oob_source.name = QStringLiteral("Bank1AnimOobSource");
        bank1_anim_oob_source.sourceTile = 65U;
        bank1_anim_oob_source.frames.push_back(vchar64::TileAnimationFrame { 65U, 8U });
        bank1_anim_oob_source.frames.push_back(vchar64::TileAnimationFrame { 75U, 8U });
        anim_set.tileAnimations.push_back(bank1_anim_oob_source);
        vchar64::TileAnimation bank1_anim_oob_frame;
        bank1_anim_oob_frame.bankIndex = 1;
        bank1_anim_oob_frame.name = QStringLiteral("Bank1AnimOobFrame");
        bank1_anim_oob_frame.sourceTile = 2U;
        bank1_anim_oob_frame.frames.push_back(vchar64::TileAnimationFrame { 2U, 8U });
        bank1_anim_oob_frame.frames.push_back(vchar64::TileAnimationFrame { 75U, 8U });
        anim_set.tileAnimations.push_back(bank1_anim_oob_frame);
        state.setAnimationSet(anim_set);

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.normalize(80, 8);
        kerning.glyphs[70].advanceWidth = 6U;
        kerning.pairs.push_back(vchar64::KerningPair { 60U, 70U, -1 });
        state.setFontKerning(kerning);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 80U });
        QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });

        // Switch Bank 1 -> Bitmap Hi-Res: Bank 0 stays Text Hi-Res (16 tiles), Bank 1
        // keeps its 80 tiles/terrains/animations/kerning, and Map 0 allocates screen colors.
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);

        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.activeBankIndex(), 1);
        QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.maxTilesForBank(0), 16);
        QCOMPARE(state.maxTilesForBank(1), 80);
        QCOMPARE(state.getTileIndex(), 50);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 70);
        QVERIFY(state.screenColorMapAt(0) != nullptr);
        QCOMPARE(state.terrainSets().size(), size_t { 1U });
        QCOMPARE(state.terrainSets()[0].bankIndex, 1);
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 60U });
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 2U });
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 80U });

        // Grow Bank 1 to 1,200 Bitmap tiles and switch back to Text Hi-Res -> clamps
        // Bank 1 to kMaxArbitraryTiles (1,024) while leaving Bank 0 (16 tiles) intact.
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1200 });
        state.mapPaint(QPoint(1, 0), 1150, false);
        state.setTileIndex(1100);
        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.maxTilesForBank(0), 16);
        QCOMPARE(state.maxTilesForBank(1), State::kMaxArbitraryTiles);
        QCOMPARE(state.getTileIndex(), State::kMaxArbitraryTiles - 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), State::kMaxArbitraryTiles - 1);
        QCOMPARE(state.screenColorMapAt(0), nullptr);

        // Undo back through the Bitmap -> Text switch, tile count growth, and Text -> Bitmap switch.
        state.undo(); // restores 1200-tile Bitmap Hi-Res Bank 1 + cell 1150
        QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.maxTilesForBank(1), 1200);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 1150);
        QVERIFY(state.screenColorMapAt(0) != nullptr);

        state.undo(); // undo mapPaint(1150)
        state.undo(); // undo setTileProperties(1200)
        state.undo(); // undo Text -> Bitmap Hi-Res switch
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.activeBankIndex(), 1);
        QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.maxTiles(), 80);
        QCOMPARE(state.getTileIndex(), 50);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 70);
        QCOMPARE(state.screenColorMapAt(0), nullptr);
        QCOMPARE(state.terrainSets()[0].bankIndex, 1);
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 60U });
        QVERIFY(state.terrainSets()[0].tileMasks.count(60U) == 1U);
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].bankIndex, 1);
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 65U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 75U });
        QCOMPARE(state.animationSet().tileAnimations[1].frames[1].tileIndex, uint16_t { 75U });
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 80U });
        QCOMPARE(state.fontKerning().glyphs[70].advanceWidth, uint16_t { 6U });
        QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });

        // Also verify Bank 0 -> Bitmap preserves Bank 1's 80-glyph kerning (no flattening).
        state.setActiveBankIndex(0);
        QCOMPARE(state.maxTiles(), 16);
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 80U });
        state.undo();
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.activeBankIndex(), 0);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 80U });
        QCOMPARE(state.fontKerning().glyphs[70].advanceWidth, uint16_t { 6U });
        QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
    }

    // 2. State::pngExportPaths() matches State::exportPNG() for multi-bank tilesets and multi-map.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        State state;
        state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
        state.mapAdd();
        const QString base = temp_dir.filePath(QStringLiteral("world.png"));
        const QStringList paths = state.pngExportPaths(base, true, true, true);
        QCOMPARE(paths.size(), 4);
        QVERIFY(paths[0].endsWith(QStringLiteral("world-charset_b0.png")));
        QVERIFY(paths[1].endsWith(QStringLiteral("world-charset_b1.png")));
        QVERIFY(paths[2].endsWith(QStringLiteral("world-map01.png")));
        QVERIFY(paths[3].endsWith(QStringLiteral("world-map02.png")));
        QVERIFY(state.exportPNG(base, true, true, true, true).isOk());
        for (const QString& path : paths) {
            QVERIFY2(QFileInfo::exists(path), qPrintable(path));
        }
    }

    // 3. Non-ECM Formulaic Interleaved swapTiles() rejects overlapping or out-of-range
    //    sub-cells without pushing an undo command, while allowing disjoint interleaved swaps.
    {
        // Case A: 2x2 interleaved=2 -> Tile 0 ({0,2,4,6}) overlaps Tile 2 ({2,4,6,8}).
        State overlap_state;
        overlap_state.setTileProperties(State::TileProperties { QSize(2, 2), 2, State::TILE_LAYOUT_FORMULA, 64 });
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (int c = 0; c < 16; ++c) {
            std::fill_n(
                charset.data() + static_cast<size_t>(c) * 8U,
                8U,
                static_cast<uint8_t>(0x10U + static_cast<unsigned int>(c)));
        }
        overlap_state.setCharsetBytes(charset.data(), charset.size());
        overlap_state.clearUndoStack();

        overlap_state.swapTiles(0, 2);
        QCOMPARE(overlap_state.undoStack()->count(), 0);
        QCOMPARE(overlap_state.charset(), charset);

        // Case B: 2x2 interleaved=80 -> Tile 16 has out-of-range sub-cell (16 + 3*80 = 256).
        State oob_state;
        oob_state.setTileProperties(State::TileProperties { QSize(2, 2), 80, State::TILE_LAYOUT_FORMULA, 64 });
        oob_state.setCharsetBytes(charset.data(), charset.size());
        oob_state.clearUndoStack();
        QCOMPARE(oob_state.getTileCharIndex(16, 1, 1), -1);

        oob_state.swapTiles(0, 16);
        QCOMPARE(oob_state.undoStack()->count(), 0);
        QCOMPARE(oob_state.charset(), charset);

        // Case C: 2x2 interleaved=64 -> Tile 0 ({0,64,128,192}) and Tile 1 ({1,65,129,193}) are disjoint.
        State valid_state;
        valid_state.setTileProperties(State::TileProperties { QSize(2, 2), 64, State::TILE_LAYOUT_FORMULA, 64 });
        State::CharsetBuffer valid_cs = State::makeDefaultCharsetBuffer();
        valid_cs[0U] = 0xAAU;
        valid_cs[64U * 8U] = 0xBBU;
        valid_cs[1U * 8U] = 0xCCU;
        valid_cs[65U * 8U] = 0xDDU;
        valid_state.setCharsetBytes(valid_cs.data(), valid_cs.size());
        valid_state.clearUndoStack();

        valid_state.swapTiles(0, 1);
        QCOMPARE(valid_state.undoStack()->count(), 1);
        QCOMPARE(valid_state.charset()[0U], uint8_t { 0xCCU });
        QCOMPARE(valid_state.charset()[64U * 8U], uint8_t { 0xDDU });
        QCOMPARE(valid_state.charset()[1U * 8U], uint8_t { 0xAAU });
        QCOMPARE(valid_state.charset()[65U * 8U], uint8_t { 0xBBU });
        valid_state.undo();
        QCOMPARE(valid_state.charset(), valid_cs);
    }

    // 4. Tile pixel edits and transforms respect activeRoomIndex() Room Color Overrides
    //    when FOREGROUND_COLOR_GLOBAL crosses the < 8 vs >= 8 Multicolor threshold.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setColorForPen(State::PEN_FOREGROUND, 1); // < 8 => Hi-Res at base level.
        State::CharsetBuffer blank = State::makeDefaultCharsetBuffer();
        state.setCharsetBytes(blank.data(), blank.size());

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(4, 4);
        state.setRoomGridDirect(grid);
        State::RoomColorOverride room0_override;
        room0_override.enabled = true;
        room0_override.penColors = { 0U, 2U, 3U, 10U, 0U }; // FG=10 (>= 8) => Multicolor in Room 0!
        state.setRoomColorOverride(0, 0, room0_override);
        state.setActiveRoomIndex(0);
        QVERIFY(state.shouldBeDisplayedInMulticolorInActiveRoom(0));
        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

        // canRotateTile must reject 4x8 multicolor tiles under the active room override,
        // and allow rotation once back on the Hi-Res base room.
        QVERIFY(!state.canRotateTile(0));
        state.setActiveRoomIndex(-1);
        QVERIFY(state.canRotateTile(0));
        state.setActiveRoomIndex(0);

        // tilePaint writes a 2-bit Multicolor pair (PEN_MULTICOLOR2 == 0b10 -> 0x80 at x=0).
        state.tilePaint(0, QPoint(0, 0), State::PEN_MULTICOLOR2, false);
        QCOMPARE(state.charset()[0U], uint8_t { 0x80U });
        QCOMPARE(state.tileGetPen(0, QPoint(0, 0)), static_cast<int>(State::PEN_MULTICOLOR2));
        QCOMPARE(state.tileGetPen(0, QPoint(1, 0)), static_cast<int>(State::PEN_MULTICOLOR2));

        // tileFlipHorizontally preserves 2-bit pairs: 0b10000000 -> 0b00000010 (0x02), NOT 0x01.
        state.tileFlipHorizontally(0);
        QCOMPARE(state.charset()[0U], uint8_t { 0x02U });

        // tileShiftLeft shifts by 2 bits (1 multicolor pixel): 0x02 -> 0x08.
        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[0U], uint8_t { 0x08U });

        // tileShiftRight shifts back by 2 bits: 0x08 -> 0x02.
        state.tileShiftRight(0);
        QCOMPARE(state.charset()[0U], uint8_t { 0x02U });

        // tileSwapPens swaps 2-bit pair PEN_MULTICOLOR2 (0b10) -> PEN_MULTICOLOR1 (0b01): 0x02 -> 0x01.
        state.tileSwapPens(0, State::PEN_MULTICOLOR1, State::PEN_MULTICOLOR2);
        QCOMPARE(state.charset()[0U], uint8_t { 0x01U });

        // tileReflectHorizontally mirrors left half into right half in 2-bit pairs.
        State::CharsetBuffer reflect_cs = State::makeDefaultCharsetBuffer();
        reflect_cs[0U] = 0x80U; // pair 0 = 0b10, others = 0b00
        state.setCharsetBytes(reflect_cs.data(), reflect_cs.size());
        state.tileReflectHorizontally(0);
        QCOMPARE(state.charset()[0U], uint8_t { 0x82U }); // pair 0 = 0b10 and pair 3 = 0b10

        // tileFloodFill fills entire blank tile with 2-bit PEN_MULTICOLOR1 (0b01 -> 0x55 per row).
        state.setCharsetBytes(blank.data(), blank.size());
        state.tileFloodFill(0, QPoint(0, 0), State::PEN_MULTICOLOR1);
        QCOMPARE(state.charset()[0U], uint8_t { 0x55U });
        QCOMPARE(state.charset()[7U], uint8_t { 0x55U });
    }
}

void TestStateAndCommands::testWave3StateRoomsFormulaSheetBanksKeymapAndAtlasCache()
{
    // 1. #23: State::setMapSize() unifies heterogeneous maps even when target size matches active map.
    {
        State state;
        state.setMapSize(QSize(10, 10));
        state.mapAdd();
        state.setActiveMapSize(QSize(6, 6));
        state.setMapIndex(0);
        QCOMPARE(state.getMapSize(0), QSize(10, 10));
        QCOMPARE(state.getMapSize(1), QSize(6, 6));
        QVERIFY(!state.hasUniformMapSizes());

        state.setMapSize(QSize(10, 10));
        QVERIFY(state.hasUniformMapSizes());
        QCOMPARE(state.getMapSize(1), QSize(10, 10));

        state.undo();
        QVERIFY(!state.hasUniformMapSizes());
        QCOMPARE(state.getMapSize(1), QSize(6, 6));
    }

    // 2. #24: activeRoomIndex resets and emits activeRoomChanged on map add/delete/resize,
    //    and _setRoomBankOverride compares against activeRoomIndex().
    {
        State state;
        state.setMapSize(QSize(8, 8));
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(4, 4); // 2x2 = 4 rooms
        state.setRoomGridDirect(grid);
        state.setActiveRoomIndex(3);
        QCOMPARE(state.activeRoomIndex(), 3);

        QSignalSpy room_spy(&state, &State::activeRoomChanged);
        state.setActiveMapSize(QSize(4, 4)); // now only 1 room (index 0)
        QCOMPARE(state.activeRoomIndex(), 0);
        QCOMPARE(room_spy.count(), 1);
        QCOMPARE(room_spy.last().first().toInt(), 0);

        state.setActiveMapSize(QSize(8, 8));
        state.setActiveRoomIndex(3);
        room_spy.clear();
        state.mapCrop(QRect(0, 0, 4, 4));
        QCOMPARE(state.activeRoomIndex(), 0);
        QCOMPARE(room_spy.count(), 1);

        room_spy.clear();
        state.mapAdd();
        QCOMPARE(state.activeRoomIndex(), -1);
        QCOMPARE(room_spy.count(), 1);
        QCOMPARE(room_spy.last().first().toInt(), -1);

        state.setActiveRoomIndex(0);
        room_spy.clear();
        state.mapDelete();
        QCOMPARE(state.activeRoomIndex(), -1);
        QCOMPARE(room_spy.count(), 1);

        // Disable room grid: stale raw _activeRoomIndex must not trigger bank sync via setRoomBankOverride.
        const int bank1 = state.addCharsetBank(QStringLiteral("B1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(0);
        grid.enabled = false;
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(0, 0, 1);
        QCOMPARE(state.activeBankIndex(), 0);
    }

    // 3. #25: swapChars() and charInsertAt()/charDeleteAt() remap maps and tile metadata in 1x1 FORMULA_SHEET.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 }));
        state.setMapSize(QSize(4, 1));
        state.mapPaint(QPoint(0, 0), 2, false);
        state.mapPaint(QPoint(1, 0), 5, false);
        state.setTileTag(2, 0xAAU);
        state.setTileTag(5, 0xBBU);
        state.clearUndoStack();

        state.swapChars(2, 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 2);
        QCOMPARE(state.getTileTag(2), uint8_t { 0xBBU });
        QCOMPARE(state.getTileTag(5), uint8_t { 0xAAU });
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 5);

        state.charInsertAt(2);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 6);
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 5);
    }

    // 4. #26: removeCharsetBank() emits clamped cursor + metadata signals and clamps Bank 0 terrain/animations.
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0U, 1U, 2U, 3U }));
        const int bank1 = state.addCharsetBank(QStringLiteral("BigBank"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 32 });
        state.setTileIndex(20);

        vchar64::TerrainSet terrain;
        terrain.name = QStringLiteral("Bank1Terrain");
        terrain.bankIndex = 1;
        terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(Qt::red) });
        terrain.tileMasks[25U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state.setTerrainSetsDirect({ terrain });

        vchar64::AnimationSet anims;
        vchar64::TileAnimation anim;
        anim.bankIndex = 1;
        anim.sourceTile = 22U;
        anim.frames = { { 22U, 4U }, { 23U, 4U } };
        anims.tileAnimations.push_back(anim);
        state.setAnimationSetDirect(anims);

        QSignalSpy tile_idx_spy(&state, &State::tileIndexUpdated);
        QSignalSpy color_spy(&state, &State::colorPropertiesUpdated);
        QSignalSpy tag_spy(&state, &State::tileTagUpdated);
        state.deleteCharsetBank(1);

        QCOMPARE(state.getTileIndex(), 3); // clamped to Bank 0 maxTiles - 1
        QVERIFY(tile_idx_spy.count() >= 1);
        QVERIFY(color_spy.count() >= 1);
        QVERIFY(tag_spy.count() >= 1);
        QVERIFY(state.terrainSets()[0].tileMasks.count(25U) == 0U);
        QVERIFY(state.animationSet().tileAnimations.empty());
    }

    // 5. #31: KeyMapPreset::kC64UpperScreen vs kC64LowerScreen are distinct and accurate.
    {
        const std::array<uint8_t, 128> upper = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64UpperScreen);
        const std::array<uint8_t, 128> lower = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64LowerScreen);
        QCOMPARE(upper[static_cast<size_t>('A')], uint8_t { 0x01U });
        QCOMPARE(upper[static_cast<size_t>('Z')], uint8_t { 0x1AU });
        QCOMPARE(upper[static_cast<size_t>('a')], uint8_t { 0x01U });
        QCOMPARE(lower[static_cast<size_t>('a')], uint8_t { 0x01U });
        QCOMPARE(lower[static_cast<size_t>('A')], uint8_t { 0x41U });
        QCOMPARE(lower[static_cast<size_t>('Z')], uint8_t { 0x5AU });
    }

    // 6. #32 & #33: TileAtlasCache::canCacheAtlas honors bankIndex, and sync() re-rasterizes
    //    stale tiles when tileTableRevision() changes without explicit markAllDirty().
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        State::CharsetBuffer cs = State::makeDefaultCharsetBuffer();
        std::fill_n(cs.data() + 0U * 8U, 8U, uint8_t { 0x00U });
        std::fill_n(cs.data() + 1U * 8U, 8U, uint8_t { 0xFFU });
        state.setCharsetBytes(cs.data(), cs.size());
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            std::vector<uint16_t> { 0U, 0U, 0U, 0U }));

        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(0).topLeft()), Palette::getColor(0));
        QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(0).topLeft()), Palette::getColor(0));

        // Mutate tileTable directly (bumping tileTableRevision) without calling markAllDirty():
        // next sync() must detect the revision change and re-rasterize both base atlas and color layer!
        state.setTileCharIndex(0, 0, 0, 1, false);
        cache.sync(state);
        QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(0).topLeft()), Palette::getColor(1));
        QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(0).topLeft()), Palette::getColor(2));

        // #32: canCacheAtlas checks requested bankIndex rather than active bank.
        QVERIFY(TileAtlasCache::canCacheAtlas(state, false, 0));
    }
}

void TestStateAndCommands::testWave4CoreDefensiveInvariants()
{
    // 1. [043] State::setCharsetBanksDirect() restores Bank 0 if active bank != 0,
    //    masks bank colors/materials, sanitizes tile names, normalizes Arbitrary
    //    tileTable (< 256), clears Formulaic tileTable, and clamps _tileIndex/_charIndex.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 }));
        state.addCharsetBank(QStringLiteral("ExistingBank1"), -1, nullptr, 0, -1);
        state.setActiveBankIndex(1);
        state.setTileIndex(7);
        state.setCharIndex(200);
        // Mark Bank 0 with a recognizable byte after switching to Bank 1.
        state.setActiveBankIndex(0);
        std::vector<uint8_t> b0_cs(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        b0_cs[0] = 0x5AU;
        state.setCharsetBytes(b0_cs.data(), b0_cs.size());
        state.setActiveBankIndex(1);
        QCOMPARE(state.activeBankIndex(), 1);

        std::vector<State::CharsetBank> replacement_banks(2);
        replacement_banks[0].name = QStringLiteral("  BankZero  ");
        replacement_banks[1].name = QStringLiteral("  BankOne  ");
        replacement_banks[1].tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
        replacement_banks[1].tileColors = { 0xF3U, 0xE7U };
        replacement_banks[1].charColors = { 0xA5U };
        replacement_banks[1].charMaterials = { 0xF2U, 0x10U };
        replacement_banks[1].tileNames = { QStringLiteral("  Wall\x01Name  "), QStringLiteral("   ") };
        replacement_banks[1].tileTable = { 5U, 999U }; // short + out-of-range >= 256

        state.setCharsetBanksDirect(std::move(replacement_banks), { 1 }, { });
        QCOMPARE(state.activeBankIndex(), 1);
        // Bank 0's live byte 0x5A was preserved because active bank switched back to 0 first.
        QCOMPARE(state.getCharsetBufferForBank(0)[0], uint8_t { 0x5AU });
        // Bank 1 invariants enforced:
        QCOMPARE(state.getColorForTileInBank(1, 0), uint8_t { 0x03U });
        QCOMPARE(state.getColorForTileInBank(1, 1), uint8_t { 0x07U });
        QCOMPARE(state.getColorForCharInBank(1, 0), uint8_t { 0x05U });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 0x02U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 0x00U });
        QCOMPARE(state.getTileName(0), State::sanitizeTileName(QStringLiteral("  Wall\x01Name  ")));
        QCOMPARE(state.tileTable().size(), static_cast<size_t>(4U));
        QCOMPARE(state.tileTable()[0], uint16_t { 5U });
        QCOMPARE(state.tileTable()[1], uint16_t { 255U });
        QCOMPARE(state.tileTable()[2], uint16_t { 0U });
        QCOMPARE(state.getTileIndex(), 3); // Clamped from 7 to [0, 3].

        // Formulaic mode clears non-empty tileTable passed to setCharsetBanksDirect().
        State formula_state;
        std::vector<State::CharsetBank> formula_banks(2);
        formula_banks[1].tileTable = { 1U, 2U, 3U };
        formula_state.setCharsetBanksDirect(std::move(formula_banks), { 0 }, { });
        const State::CharsetBank captured = formula_state.captureCharsetBank(1);
        QVERIFY(captured.tileTable.empty());
    }

    // 2. [047] setTilePropertiesDirect() & setTileTableDirect() are bank-scoped and leave inactive banks untouched.
    {
        State state;
        state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, 0, -1);
        state.setActiveBankIndex(1);
        state.setTileTagDirect(10, 7U);
        state.setTileNameDirect(10, QStringLiteral("HighTile"));
        state.setActiveBankIndex(0);

        // Switch Bank 0 from Formulaic 1x1 to Arbitrary 2x2 (4 tiles) via setTilePropertiesDirect():
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        const State::CharsetBank bank1 = state.captureCharsetBank(1);
        QCOMPARE(bank1.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(bank1.tileProperties.size, QSize(1, 1));
        QVERIFY(bank1.tileTable.empty());
        QCOMPARE(state.getTileTagInBank(1, 10), uint8_t { 7U });
        QCOMPARE(state.getTileNameInBank(1, 10), QStringLiteral("HighTile"));

        // Switch Bank 0 back to Formulaic 1x1 via setTileTableDirect():
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));
        const State::CharsetBank bank1_after = state.captureCharsetBank(1);
        QVERIFY(bank1_after.tileTable.empty());
        QCOMPARE(state.getTileTagInBank(1, 10), uint8_t { 7U });
    }

    // 3. [099] EXPORT_FEATURE_ENTITIES included in SELECTABLE_MASK (0x0FE7) and VALID_MASK (0x0FFF).
    QCOMPARE(static_cast<uint16_t>(State::EXPORT_FEATURE_SELECTABLE_MASK), uint16_t { 0x0FE7U });
    QCOMPARE(static_cast<uint16_t>(State::EXPORT_FEATURE_VALID_MASK), uint16_t { 0x0FFFU });
    QVERIFY((State::EXPORT_FEATURE_SELECTABLE_MASK & State::EXPORT_FEATURE_ENTITIES) != 0);
    QVERIFY((State::EXPORT_FEATURE_VALID_MASK & State::EXPORT_FEATURE_ENTITIES) != 0);

    // 4. [060] TileAtlasCache::atlasImageForColor() preserves room & explicit bank coherence.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setRoomGrid(State::RoomGridConfig { true, QSize(4, 4), false });
        State::RoomColorOverride room1;
        room1.enabled = true;
        room1.penColors = { 6U, 5U, 7U, 11U, 1U }; // Room 1 BG = Blue (6)
        state.setRoomColorOverrideDirect(0, 1, room1);

        state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, 0, -1);
        state.setActiveBankIndex(1);
        std::vector<uint8_t> cs1(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        cs1[0] = 0x80U; // Bank 1 char 0 has top-left pixel set (fg), rest bg
        state.setCharsetBytes(cs1.data(), cs1.size());
        state.setActiveBankIndex(0);
        std::vector<uint8_t> cs0(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        state.setCharsetBytes(cs0.data(), cs0.size()); // Bank 0 char 0 is blank

        TileAtlasCache cache;
        cache.sync(state, /*roomIndex=*/1, /*bankIndex=*/1);
        const QImage& layer_red = cache.atlasImageForColor(state, 2);
        QVERIFY(!layer_red.isNull());
        const QRect r0 = cache.sourceRectForTile(0);
        // Pixel (0, 0) uses Bank 1 glyph bit (fg=Red 2), pixel (1, 0) uses Room 1 BG (Blue 6)!
        QCOMPARE(layer_red.pixelColor(r0.left(), r0.top()), Palette::getColor(2));
        QCOMPARE(layer_red.pixelColor(r0.left() + 1, r0.top()), Palette::getColor(6));
    }

    // 5. [061] DocumentImageRenderer ARGB32 target guard safely rejects non-32-bit targets.
    {
        State state;
        QImage gray(16, 16, QImage::Format_Grayscale8);
        gray.fill(0x55);
        const uint8_t glyph[8] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
        DocumentImageRenderer::drawCharGlyphToImage(state, gray, 0, 0, glyph, 0, 0);
        QCOMPARE(gray.constScanLine(0)[0], uchar { 0x55 });

        QImage rgb888(8, 8, QImage::Format_RGB888);
        rgb888.fill(Qt::black);
        DocumentImageRenderer::rasterizeTileMicroThumbnail(state, rgb888, 0, 1, 1, 1, -1, qRgb(255, 0, 0));
        QCOMPARE(rgb888.pixelColor(0, 0), QColor(Qt::black));
    }

    // 6. [100] Multi-bank fast-path map usage scanners match room-bank-override behavior.
    {
        State state;
        state.setMapSize(QSize(4, 4));
        state.addImportedMap(QSize(4, 4), State::MapBuffer(16U, uint16_t { 5U }), { }, { }, QStringLiteral("Map2"));
        state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, 0, -1);
        state.setMapBankIndex(0, 0);
        state.setMapBankIndex(1, 1);
        state.setMapIndex(0);
        state.mapPaint(QPoint(1, 1), 5, false);

        state.setActiveBankIndex(0);
        QCOMPARE(state.findTileUsagesInMap(5, 0).size(), static_cast<size_t>(1U));
        QCOMPARE(state.findTileUsagesInMap(5, 1).size(), static_cast<size_t>(0U));
        QCOMPARE(state.countTileUsagesAcrossMaps(5), 1);
        QCOMPARE(state.findCharUsagesInMap(5, 0).size(), static_cast<size_t>(1U));
        QCOMPARE(state.findCharUsagesInMap(5, 1).size(), static_cast<size_t>(0U));

        state.setActiveBankIndex(1);
        QCOMPARE(state.findTileUsagesInMap(5, 0).size(), static_cast<size_t>(0U));
        QCOMPARE(state.findTileUsagesInMap(5, 1).size(), static_cast<size_t>(16U));
        QCOMPARE(state.countTileUsagesAcrossMaps(5), 16);
    }
}

void TestStateAndCommands::testCharSlotShiftAndSwapInNonDividing1x1SheetLayout()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));

    // 1x1 2D Sheet with row stride 10 in Hi-Res yields 25 rows * 10 cols = 250 tiles,
    // strictly less than activeCharCount() == 256.
    const State::TileProperties sheet_props {
        QSize(1, 1),
        10,
        State::TILE_LAYOUT_FORMULA_SHEET,
        0
    };
    state.setTileProperties(sheet_props);
    QCOMPARE(state.activeCharCount(), 256);
    QCOMPARE(state.maxTiles(), 250);
    QVERIFY(!state.isIdentity1x1FormulaLayout());

    // Populate distinctive glyph bytes, map cells (including tile 249), tile tags,
    // tile names, terrain sets, and font kerning (all 250-tile indexed).
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
    for (int ch = 0; ch < 256; ++ch) {
        std::fill_n(charset.data() + static_cast<size_t>(ch) * 8U, 8U, static_cast<uint8_t>(ch & 0xFF));
    }
    state.setCharsetBytes(charset.data(), charset.size());
    state.mapPaint(QPoint(0, 0), 0, false);
    state.mapPaint(QPoint(1, 0), 5, false);
    state.mapPaint(QPoint(2, 0), 249, false);
    state.setTileTagDirect(0, 3U);
    state.setTileTagDirect(249, 7U);
    state.setTileNameDirect(0, QStringLiteral("Zero"));
    state.setTileNameDirect(249, QStringLiteral("LastTile"));

    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.glyphs.assign(250U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
    kerning.glyphs[249] = vchar64::GlyphSpacingMetric { 1, 6U, U'Z' };
    kerning.setPairDelta(5U, 249U, -2);
    state.setFontKerningDirect(kerning);

    vchar64::TerrainSet terrain_set;
    terrain_set.name = QStringLiteral("SheetTerrain");
    terrain_set.bankIndex = 0;
    terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Grass"), QColor(Qt::green) });
    const vchar64::TerrainTileMask expected_mask { 1U, { 1U, 1U, 1U, 1U } };
    terrain_set.tileMasks[249U] = expected_mask;
    state.setTerrainSetsDirect({ terrain_set });
    state.clearUndoStack();

    const auto assert_invariants = [&]() {
        QCOMPARE(state.maxTiles(), 250);
        for (const uint16_t cell : state.map()) {
            QVERIFY2(static_cast<int>(cell) < state.maxTiles(), "Map cell exceeded maxTiles()");
        }
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(250U));
        QCOMPARE(state.fontKerning().pairDelta(5U, 249U), int16_t { -2 });
        QCOMPARE(state.getTileTag(249), uint8_t { 7U });
        QCOMPARE(state.getTileName(249), QStringLiteral("LastTile"));
        QCOMPARE(state.terrainSets().size(), static_cast<size_t>(1U));
        QCOMPARE(state.terrainSets()[0].tileMasks.at(249U), expected_mask);
    };

    // 1. Insert char slot 0 + Undo + Redo (previously overflowed 250-element buffers up to 255).
    state.charInsertAt(0);
    QCOMPARE(state.charset()[0], uint8_t { 0U });
    QCOMPARE(state.charset()[8], uint8_t { 0U });
    QCOMPARE(state.charset()[16], uint8_t { 1U });
    assert_invariants();

    state.undo();
    QCOMPARE(state.charset(), charset);
    assert_invariants();

    state.redo();
    QCOMPARE(state.charset()[16], uint8_t { 1U });
    assert_invariants();
    state.undo();

    // 2. Delete char slot 0 + Undo + Redo.
    state.charDeleteAt(0);
    QCOMPARE(state.charset()[0], uint8_t { 1U });
    QCOMPARE(state.charset()[255U * 8U], uint8_t { 0U });
    assert_invariants();

    state.undo();
    QCOMPARE(state.charset(), charset);
    assert_invariants();

    state.redo();
    QCOMPARE(state.charset()[0], uint8_t { 1U });
    assert_invariants();
    state.undo();

    // 3. Swap char 0 with out-of-tile-range char 255 + Undo + Redo.
    state.swapChars(0, 255);
    QCOMPARE(state.charset()[0], uint8_t { 255U });
    QCOMPARE(state.charset()[255U * 8U], uint8_t { 0U });
    assert_invariants();

    state.undo();
    QCOMPARE(state.charset(), charset);
    assert_invariants();

    state.redo();
    QCOMPARE(state.charset()[0], uint8_t { 255U });
    assert_invariants();
}

void TestStateAndCommands::testMultiBankTileEditsPreserveFontKerning()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));

    // Bank 0 starts with 10 Arbitrary tiles.
    const State::TileProperties bank0_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 10 };
    std::vector<uint16_t> bank0_table(10U);
    for (uint16_t i = 0U; i < 10U; ++i) {
        bank0_table[i] = i;
    }
    QVERIFY(state.setTileTableDirect(bank0_props, bank0_table));

    // Bank 1 has 50 Arbitrary tiles.
    const int bank1_index = state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
    QCOMPARE(bank1_index, 1);
    state.setActiveBankIndex(1);
    const State::TileProperties bank1_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 50 };
    std::vector<uint16_t> bank1_table(50U);
    for (uint16_t i = 0U; i < 50U; ++i) {
        bank1_table[i] = i;
    }
    QVERIFY(state.setTileTableDirect(bank1_props, bank1_table));

    // Switch back to smaller Bank 0 (10 tiles) while Bank 1 has 50 tiles.
    state.setActiveBankIndex(0);
    QCOMPARE(state.maxTiles(), 10);
    QCOMPARE(state.maxTilesForBank(1), 50);
    QCOMPARE(state.maxTilesAcrossBanks(), 50);

    const vchar64::GlyphSpacingMetric metric_20 { 1, 6U, U'A' };
    const vchar64::GlyphSpacingMetric metric_35 { -1, 7U, U'V' };
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.glyphs.assign(50U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
    kerning.glyphs[20] = metric_20;
    kerning.glyphs[35] = metric_35;
    kerning.setPairDelta(20U, 35U, -3);
    state.setFontKerningDirect(kerning);
    state.clearUndoStack();

    const auto assert_bank1_kerning_intact = [&]() {
        QVERIFY(state.fontKerning().enabled);
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(50U));
        QCOMPARE(state.fontKerning().glyphs[20], metric_20);
        QCOMPARE(state.fontKerning().glyphs[35], metric_35);
        QCOMPARE(state.fontKerning().pairDelta(20U, 35U), int16_t { -3 });
    };

    // 1. tileAdd() + Undo on Bank 0.
    state.tileAdd();
    QCOMPARE(state.maxTiles(), 11);
    assert_bank1_kerning_intact();
    state.undo();
    QCOMPARE(state.maxTiles(), 10);
    assert_bank1_kerning_intact();

    // 2. tileDuplicate() + Undo on Bank 0.
    state.tileDuplicate(2);
    QCOMPARE(state.maxTiles(), 11);
    assert_bank1_kerning_intact();
    state.undo();
    QCOMPARE(state.maxTiles(), 10);
    assert_bank1_kerning_intact();

    // 3. tileDelete() + Undo on Bank 0.
    state.tileDelete(2);
    QCOMPARE(state.maxTiles(), 9);
    assert_bank1_kerning_intact();
    state.undo();
    QCOMPARE(state.maxTiles(), 10);
    assert_bank1_kerning_intact();

    // 4. swapTiles() + Undo on Bank 0.
    state.swapTiles(1, 3);
    assert_bank1_kerning_intact();
    state.undo();
    assert_bank1_kerning_intact();

    // 5. replaceTileset() + Undo on Bank 0.
    const State::TileProperties replaced_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
    const std::vector<uint16_t> replaced_table { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U };
    state.replaceTileset(replaced_props, replaced_table);
    QCOMPARE(state.maxTiles(), 8);
    assert_bank1_kerning_intact();
    state.undo();
    QCOMPARE(state.maxTiles(), 10);
    assert_bank1_kerning_intact();

    // 6. setTileProperties() + Undo (`_restoreTileProperties()`) on Bank 0.
    const State::TileProperties grown_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 12 };
    state.setTileProperties(grown_props);
    QCOMPARE(state.maxTiles(), 12);
    assert_bank1_kerning_intact();
    state.undo();
    QCOMPARE(state.maxTiles(), 10);
    assert_bank1_kerning_intact();
}

void TestStateAndCommands::testAuditWave6DeleteBankClampingAndFillMapCoordRelease()
{
    // 1. [#10] Deleting a larger charset bank clamps remapped map cells (both whole-map
    //    and room-override maps) against Bank 0's tile count and normalizes `_fontKerning`,
    //    and Undo restores both `_maps` and `_fontKerning` bit-for-bit.
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 },
            { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U }));
        state.setMapSize(QSize(4, 2));
        state.setRoomGrid(State::RoomGridConfig { true, QSize(2, 2), false });
        state.mapAdd(); // Map 1 (whole-map Bank 1)
        state.setMapIndex(0);

        const int bank1 = state.addCharsetBank(QStringLiteral("LargeBank"));
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(1);
        std::vector<uint16_t> bank1_table(32U);
        for (size_t i = 0U; i < bank1_table.size(); ++i) {
            bank1_table[i] = static_cast<uint16_t>(i);
        }
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 32 },
            bank1_table));
        QCOMPARE(state.maxTilesForBank(0), 8);
        QCOMPARE(state.maxTilesForBank(1), 32);

        // Map 0: Room 0 uses Bank 0 (tile 5), Room 1 overrides to Bank 1 (tile 25).
        state.setMapBankIndex(0, 0);
        state.setRoomBankOverride(0, 1, 1);
        state.setMapIndex(0);
        state.mapPaint(QPoint(0, 0), 5, false);
        state.mapPaint(QPoint(2, 0), 25, false);
        state.mapPaint(QPoint(3, 1), 31, false);

        // Map 1: whole-map assigned to Bank 1 (tiles 20 and 30).
        state.setMapBankIndex(1, 1);
        state.setMapIndex(1);
        state.mapPaint(QPoint(0, 0), 20, false);
        state.mapPaint(QPoint(3, 1), 30, false);

        // Enable proportional kerning sized to maxTilesAcrossBanks() == 32 with upper-bank pairs.
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(32U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[20] = vchar64::GlyphSpacingMetric { 1, 6U, U'A' };
        kerning.glyphs[30] = vchar64::GlyphSpacingMetric { -1, 7U, U'V' };
        kerning.setPairDelta(20U, 30U, -3);
        state.setFontKerningDirect(kerning);
        state.clearUndoStack();

        QSignalSpy kerning_spy(&state, &State::fontKerningUpdated);
        state.deleteCharsetBank(1);

        QCOMPARE(state.bankCount(), 1);
        QCOMPARE(state.maxTilesForBank(0), 8);
        // Map 0 Room 0 untouched (5), Room 1 clamped from 25/31 -> 7.
        QCOMPARE(state.maps()[0][0U], uint16_t { 5U });
        QCOMPARE(state.maps()[0][2U], uint16_t { 7U });
        QCOMPARE(state.maps()[0][7U], uint16_t { 7U });
        // Map 1 clamped from 20/30 -> 7.
        QCOMPARE(state.maps()[1][0U], uint16_t { 7U });
        QCOMPARE(state.maps()[1][7U], uint16_t { 7U });
        // Kerning normalized to Bank 0's 8 tiles and upper-bank pair pruned.
        QCOMPARE(state.fontKerning().pairDelta(20U, 30U), int16_t { 0 });
        QVERIFY(kerning_spy.count() >= 1);

        // Undo restores Bank 1, original map cells (25, 31, 20, 30), and full 32-glyph kerning.
        state.undo();
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.maps()[0][0U], uint16_t { 5U });
        QCOMPARE(state.maps()[0][2U], uint16_t { 25U });
        QCOMPARE(state.maps()[0][7U], uint16_t { 31U });
        QCOMPARE(state.maps()[1][0U], uint16_t { 20U });
        QCOMPARE(state.maps()[1][7U], uint16_t { 30U });
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(32U));
        QCOMPARE(state.fontKerning().glyphs[20], (vchar64::GlyphSpacingMetric { 1, 6U, U'A' }));
        QCOMPARE(state.fontKerning().pairDelta(20U, 30U), int16_t { -3 });
    }

    // 2. [#13] FillMapCommand releases `_plan.coords` immediately after first redo()
    //    and recomputes cleanly on subsequent redo() calls while preserving interior walls;
    //    ClearMapCommand in GLOBAL foreground mode leaves color map untouched across undo/redo.
    {
        State state;
        state.setMapSize(QSize(6, 5));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.mapClear(1);
        // Place an interior wall at (2, 2) and an enclosed cell check.
        state.mapPaint(QPoint(2, 2), 9, false);
        state.clearUndoStack();

        State::FloodFillPlan plan = state.collectFloodFillRegion(QPoint(0, 0), 1U, 4U);
        QCOMPARE(plan.coords.size(), static_cast<size_t>(29U));

        auto* const fill_cmd = new FillMapCommand(&state, std::move(plan), 4U);
        state.getUndoStack()->push(fill_cmd);

        QCOMPARE(fill_cmd->retainedPlanCoordCount(), static_cast<size_t>(0U));
        QCOMPARE(fill_cmd->retainedPlanCoordCapacity(), static_cast<size_t>(0U));
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4);
        QCOMPARE(state.getTileIndexFromMap(QPoint(5, 4)), 4);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 9);

        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(5, 4)), 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 9);

        state.redo();
        QCOMPARE(fill_cmd->retainedPlanCoordCount(), static_cast<size_t>(0U));
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4);
        QCOMPARE(state.getTileIndexFromMap(QPoint(5, 4)), 4);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 9);

        // ClearMapCommand in GLOBAL mode does not copy/alter the color map.
        state.colorMapPaint(QRect(0, 0, 2, 2), 6);
        state.clearUndoStack();
        state.mapClear(3);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 3);
        QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 6);
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4);
        QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 6);
    }
}

void TestStateAndCommands::testPonytailAuditCoreStateCacheAndRoomOverrideRegressions()
{
    // 1. #6: setAnimationSet / setAnimationSetDirect clamp bankIndex, per-bank tileIndex, and charIndex.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(4, 4), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(state.maxTiles(), 16);

        vchar64::AnimationSet unclamped_animations;
        vchar64::TileAnimation bad_bank;
        bad_bank.bankIndex = 5;
        bad_bank.sourceTile = 0U;
        bad_bank.frames.push_back(vchar64::TileAnimationFrame { 1U, 4U });
        unclamped_animations.tileAnimations.push_back(bad_bank);

        vchar64::TileAnimation bad_frame;
        bad_frame.bankIndex = 0;
        bad_frame.sourceTile = 0U;
        bad_frame.frames.push_back(vchar64::TileAnimationFrame { 999U, 8U });
        unclamped_animations.tileAnimations.push_back(bad_frame);

        vchar64::TileAnimation partial_good;
        partial_good.bankIndex = 0;
        partial_good.sourceTile = 2U;
        partial_good.frames.push_back(vchar64::TileAnimationFrame { 3U, 4U });
        partial_good.frames.push_back(vchar64::TileAnimationFrame { 999U, 4U });
        unclamped_animations.tileAnimations.push_back(partial_good);

        vchar64::CharCycleAnimation bad_cycle_bank;
        bad_cycle_bank.bankIndex = 3;
        bad_cycle_bank.charIndex = 1U;
        unclamped_animations.charCycles.push_back(bad_cycle_bank);

        vchar64::CharCycleAnimation bad_cycle_char;
        bad_cycle_char.bankIndex = 0;
        bad_cycle_char.charIndex = 400U;
        unclamped_animations.charCycles.push_back(bad_cycle_char);

        state.setAnimationSetDirect(unclamped_animations);
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, uint16_t { 2U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames.size(), size_t { 1U });
        QCOMPARE(state.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 3U });
        QVERIFY(state.animationSet().charCycles.empty());
    }

    // 2. #11: TileAtlasCache::markTilesDirtyForChars() does not swallow tile-table invalidation.
    {
        const int saved_palette = Palette::activePalette();
        const auto restore_palette = qScopeGuard([saved_palette]() {
            Palette::setActivePalette(saved_palette);
        });
        Palette::setActivePalette(Palette::PEPTO);

        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 }));
        State::CharsetBuffer charset = state.charset();
        std::fill_n(charset.data() + 42U * 8U, 8U, uint8_t { 0x00U });
        std::fill_n(charset.data() + 43U * 8U, 8U, uint8_t { 0xFFU });
        state.setCharsetBytes(charset.data(), charset.size());
        state.setTileCharIndex(7, 0, 0, 42, false);

        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(7).topLeft()), Palette::getColor(0));

        // Reassign tile 7 from char 42 -> char 43, then mark char 42 dirty BEFORE sync().
        state.setTileCharIndex(7, 0, 0, 43, false);
        cache.markTilesDirtyForChars(42, 1, state);
        cache.sync(state);
        QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(7).topLeft()), Palette::getColor(1));
    }

    // 3. #13: Shrinking/cropping maps prunes out-of-range room overrides and Undo restores them.
    {
        State state;
        state.setMapSize(QSize(40, 24));
        state.clearUndoStack();
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(20, 12);
        state.setRoomGridDirect(grid);
        QCOMPARE(state.roomCountForMap(0), 4);

        const int bank1 = state.addCharsetBank(QStringLiteral("B1"), 0);
        QCOMPARE(bank1, 1);
        state.setRoomBankOverride(0, 3, bank1);
        State::RoomColorOverride room3_color;
        room3_color.enabled = true;
        room3_color.penColors = { 2U, 3U, 4U, 5U, 6U };
        state.setRoomColorOverride(0, 3, room3_color);
        QCOMPARE(state.bankReferenceCount(bank1), 1);
        QVERIFY(state.hasRoomColorOverrides(0));
        QVERIFY(state.hasRoomBankOverrides(0));

        state.setMapSize(QSize(20, 12));
        QCOMPARE(state.roomCountForMap(0), 1);
        QCOMPARE(state.bankReferenceCount(bank1), 0);
        QVERIFY(!state.hasRoomColorOverrides(0));
        QVERIFY(!state.hasRoomBankOverrides(0));

        state.undo();
        QCOMPARE(state.roomCountForMap(0), 4);
        QCOMPARE(state.bankReferenceCount(bank1), 1);
        QVERIFY(state.hasRoomColorOverrides(0));
        QVERIFY(state.hasRoomBankOverrides(0));
        QCOMPARE(state.roomBankOverride(3, 0), bank1);
        QVERIFY(state.roomColorOverride(0, 3) != nullptr);
    }

    // 4. #14: DocumentImageRenderer::renderCharset() works in Bitmap + PER_TILE + Arbitrary mode.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        State::CharsetBuffer charset = state.charset();
        std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0xFFU });
        state.setCharsetBytes(charset.data(), charset.size());
        state.setTileCharIndex(2, 0, 0, 5, false);
        State::TileColorsBuffer tile_colors = state.tileColors();
        tile_colors[2] = 7U;
        tile_colors[5] = 4U;
        state.setTileColorsDirect(tile_colors.data(), tile_colors.size());

        // Default maxChars = -1 uses arbitrary tile ownership lookup (char 5 owned by tile 2 -> color 7).
        const QImage charset_image = DocumentImageRenderer::renderCharset(state);
        QVERIFY(!charset_image.isNull());
        QCOMPARE(charset_image.pixelColor(5 * 8, 0), Palette::getColor(7));

        // Explicit maxChars > 0 takes the direct bitmap tile-color fast path (char 5 -> tile_colors[5] = 4).
        const QImage fast_path_image = DocumentImageRenderer::renderCharset(
            state,
            /*transparentBackground=*/false,
            /*roomIndex=*/-1,
            /*columns=*/16,
            /*maxChars=*/256);
        QVERIFY(!fast_path_image.isNull());
        QCOMPARE(fast_path_image.pixelColor(5 * 8, 0), Palette::getColor(4));
    }

    // 5. #18: State::sanitizeTileName() is idempotent when a space lands at index 31.
    {
        const QString first = State::sanitizeTileName(QString(31, QLatin1Char('A')) + QStringLiteral(" B"));
        const QString second = State::sanitizeTileName(first);
        QCOMPARE(first, second);
        QCOMPARE(first, QString(31, QLatin1Char('A')));
    }

    // 6. #20: PaintMapCellsCommand coalesces duplicate edits to the same cell on mergeWith().
    {
        State state;
        state.setMapSize(QSize(8, 8));
        state.mapClear(0);
        state.clearUndoStack();
        for (int step = 0; step < 50; ++step) {
            std::vector<State::MapCellEdit> edits;
            State::MapCellEdit edit;
            edit.coord = QPoint(2, 2);
            edit.tile = static_cast<uint16_t>(step % 10);
            edit.applyColor = true;
            edit.color = static_cast<uint8_t>((step % 15) + 1);
            edits.push_back(edit);
            state.mapPaintCells(edits, /*mergeable=*/true, QStringLiteral("Brush"));
        }
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 9);
        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 0);
        state.redo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 9);
    }
}

void TestStateAndCommands::testPerBankSparseScreenColorMapsLifecycleAndAsanSafety()
{
    const auto assert_sparse_invariants = [](const State& state) {
        QCOMPARE(state.screenColorMaps().size(), state.maps().size());
        bool expected_any = false;
        for (int map_index = 0; map_index < state.getMapCount(); ++map_index) {
            const size_t slot = static_cast<size_t>(map_index);
            if (state.isBitmapModeForMap(map_index)) {
                QVERIFY(state.screenColorMapAt(map_index) != nullptr);
                QCOMPARE(state.screenColorMapAt(map_index)->size(), state.mapAt(map_index).size());
                expected_any = true;
            } else {
                QCOMPARE(state.screenColorMapAt(map_index), nullptr);
                QVERIFY(state.screenColorMaps()[slot].empty());
            }
        }
        QCOMPARE(state.hasAnyScreenColorMap(), expected_any);
    };

    // 1. Construction & reset() maintain sparse parallel `_screenColorMaps` (Landmine #1).
    {
        State state(QString(), QSize(6, 4));
        assert_sparse_invariants(state);
        QVERIFY(!state.hasAnyScreenColorMap());
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        assert_sparse_invariants(state);
        QVERIFY(state.hasAnyScreenColorMap());
        state.reset();
        assert_sparse_invariants(state);
        QVERIFY(!state.hasAnyScreenColorMap());
    }

    // 2. Copy constructor / copyState() preserves Bitmap Map 1 screen colors while Text Bank 0 is active (Landmine #2).
    {
        State state(QString(), QSize(4, 3));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(320);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("BitmapBank"),
            -1,
            &bitmap_cs,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bitmap_bank, 1);
        state.addImportedMap(
            QSize(4, 3),
            State::MapBuffer(12U, uint16_t { 10U }),
            State::ColorMapBuffer(12U, uint8_t { 0x05U }),
            State::ScreenColorMapBuffer(12U, uint8_t { 0x3AU }),
            QStringLiteral("BitmapMap"),
            bitmap_bank);
        // Switch active bank back to Text Bank 0 before copying!
        state.setActiveBankIndex(0);
        QVERIFY(!state.isBitmapMode());
        assert_sparse_invariants(state);

        State copy;
        copy.copyState(state);
        assert_sparse_invariants(copy);
        QCOMPARE(copy.screenColorMapAt(0), nullptr);
        QVERIFY(copy.screenColorMapAt(1) != nullptr);
        QCOMPARE((*copy.screenColorMapAt(1))[0], uint8_t { 0x3AU });
    }

    // 3. Uniform & variable resize on mixed Bitmap/Text maps (Landmines #3, #4).
    {
        State state(QString(), QSize(4, 3));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("Title"),
            -1,
            &bitmap_cs,
            0,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bitmap_bank, 1);
        state.screenColorMapPaint(QPoint(1, 1), uint8_t { 0x7EU });
        state.addImportedMap(
            QSize(4, 3),
            State::MapBuffer(12U, uint16_t { 3U }),
            State::ColorMapBuffer(12U, uint8_t { 0x09U }),
            { },
            QStringLiteral("TextLevel"),
            0);
        assert_sparse_invariants(state);
        QVERIFY(state.hasUniformMapSizes());

        // Uniform resize: Map 0 (Bitmap) resizes & preserves 0x7E; Map 1 (Text) stays empty.
        state.setMapSize(QSize(6, 5));
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), 0x7E);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), 0x7E);

        // Variable resize on Text Map 1 and Bitmap Map 0.
        state.setMapIndex(1);
        state.setActiveMapSize(QSize(5, 4));
        assert_sparse_invariants(state);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        state.setMapIndex(0);
        state.setActiveMapSize(QSize(3, 2));
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), 0x7E);
        state.undo();
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(state.getMapSize(0), QSize(4, 3));
        QCOMPARE(state.getMapSize(1), QSize(4, 3));
    }

    // 4. Crop map (uniform & variable) on mixed Bitmap/Text maps under ASan (Landmine #5).
    {
        State state(QString(), QSize(4, 4));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("Bitmap"),
            -1,
            &bitmap_cs,
            0,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bitmap_bank, 1);
        state.screenColorMapPaint(QPoint(2, 2), uint8_t { 0xB4U });
        state.addImportedMap(QSize(4, 4), State::MapBuffer(16U, uint16_t { 1U }), { }, { }, QStringLiteral("Text"), 0);
        assert_sparse_invariants(state);

        // Uniform crop while Text Map 1 is active.
        state.setMapIndex(1);
        state.mapCrop(QRect(1, 1, 2, 2));
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), 0xB4);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(2, 2)), 0xB4);

        // Variable crop while Text Map 1 is active and while Bitmap Map 0 is active.
        state.setMapIndex(1);
        state.setActiveMapSize(QSize(5, 5));
        state.mapCrop(QRect(0, 0, 3, 3));
        assert_sparse_invariants(state);
        state.setMapIndex(0);
        state.mapCrop(QRect(2, 2, 2, 2));
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0xB4);
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(2, 2)), 0xB4);
    }

    // 5. Row/Col insert & delete + uniform slice-index alignment when Text maps precede Bitmap maps (Landmine #6).
    {
        State state(QString(), QSize(3, 3));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("Bitmap"),
            -1,
            &bitmap_cs,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        // Map 0 = Text (Bank 0), Map 1 = Bitmap, Map 2 = Text (Bank 0), Map 3 = Bitmap.
        State::ScreenColorMapBuffer screen1 = { 0x10U, 0x11U, 0x12U, 0x20U, 0x21U, 0x22U, 0x30U, 0x31U, 0x32U };
        State::ScreenColorMapBuffer screen3 = { 0xA0U, 0xA1U, 0xA2U, 0xB0U, 0xB1U, 0xB2U, 0xC0U, 0xC1U, 0xC2U };
        state.addImportedMap(QSize(3, 3), State::MapBuffer(9U, 1U), { }, screen1, QStringLiteral("B1"), bitmap_bank);
        state.addImportedMap(QSize(3, 3), State::MapBuffer(9U, 2U), { }, { }, QStringLiteral("T2"), 0);
        state.addImportedMap(QSize(3, 3), State::MapBuffer(9U, 3U), { }, screen3, QStringLiteral("B3"), bitmap_bank);
        assert_sparse_invariants(state);
        QVERIFY(state.hasUniformMapSizes());

        // Delete row 1 while Text Map 0 is active -> undo must restore exact row 1 slices on Map 1 & Map 3!
        state.setMapIndex(0);
        state.mapDeleteRow(1);
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(1, QPoint(1, 1)), 0x31);
        QCOMPARE(state.getScreenColorFromMap(3, QPoint(2, 1)), 0xC2);
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(*state.screenColorMapAt(1), screen1);
        QCOMPARE(*state.screenColorMapAt(3), screen3);

        // Delete col 1 while Bitmap Map 1 is active -> undo must restore exact col 1 slices on Map 1 & Map 3!
        state.setMapIndex(1);
        state.mapDeleteColumn(1);
        assert_sparse_invariants(state);
        QCOMPARE(state.getScreenColorFromMap(1, QPoint(1, 1)), 0x22);
        QCOMPARE(state.getScreenColorFromMap(3, QPoint(1, 2)), 0xC2);
        state.undo();
        assert_sparse_invariants(state);
        QCOMPARE(*state.screenColorMapAt(1), screen1);
        QCOMPARE(*state.screenColorMapAt(3), screen3);

        // Insert row & col + undo.
        state.mapInsertRow(1);
        assert_sparse_invariants(state);
        state.undo();
        QCOMPARE(*state.screenColorMapAt(1), screen1);
        QCOMPARE(*state.screenColorMapAt(3), screen3);

        state.mapInsertColumn(1);
        assert_sparse_invariants(state);
        state.undo();
        QCOMPARE(*state.screenColorMapAt(1), screen1);
        QCOMPARE(*state.screenColorMapAt(3), screen3);
    }

    // 6. Direct map replacement (Landmines #7, #8).
    {
        State state(QString(), QSize(3, 3));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("Bitmap"),
            -1,
            &bitmap_cs,
            0,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        state.screenColorMapPaint(QPoint(0, 0), uint8_t { 0x69U });
        state.addImportedMap(QSize(3, 3), State::MapBuffer(9U, 0U), { }, { }, QStringLiteral("Text"), 0);
        state.setMapIndex(1);
        state.setActiveBankIndex(bitmap_bank); // Inspect Bitmap bank while active map is Text!
        QVERIFY(state.replaceActiveMapDirect(QSize(2, 2), State::MapBuffer(4U, 2U), { }));
        assert_sparse_invariants(state);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        QVERIFY(state.screenColorMapAt(0) != nullptr);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x69);

        // replaceMaps with Text Bank 0 keeps screenColorMaps().size() == maps().size().
        State text_state;
        QVERIFY(text_state.replaceMaps(QSize(2, 2), { State::MapBuffer(4U, 0U), State::MapBuffer(4U, 1U) }));
        assert_sparse_invariants(text_state);
    }

    // 7. Imported buffer assignment accepts sparse planes & rejects malformed ones (Landmine #9).
    {
        State state;
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer(300);
        const std::vector<State::MapBuffer> maps = {
            State::MapBuffer(4U, 0U),
            State::MapBuffer(4U, 1U),
            State::MapBuffer(4U, 2U),
        };
        const std::vector<State::ScreenColorMapBuffer> sparse_screens = {
            State::ScreenColorMapBuffer(4U, 0x41U),
            State::ScreenColorMapBuffer { },
            State::ScreenColorMapBuffer(4U, 0x82U),
        };
        // Reject wrong-sized non-empty plane.
        const std::vector<State::ScreenColorMapBuffer> bad_screens = {
            State::ScreenColorMapBuffer(4U, 0x41U),
            State::ScreenColorMapBuffer(3U, 0x55U),
            State::ScreenColorMapBuffer(4U, 0x82U),
        };
        QVERIFY(!state.assignImportedBuffers(
            bitmap_cs,
            colors,
            QSize(2, 2),
            maps,
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            { },
            bad_screens));
        QVERIFY(state.assignImportedBuffers(
            bitmap_cs,
            colors,
            QSize(2, 2),
            maps,
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            { },
            sparse_screens));
        QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(3U));
        QVERIFY(state.screenColorMapAt(0) != nullptr);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        QVERIFY(state.screenColorMapAt(2) != nullptr);

        // Variable maps sparse acceptance & rejection.
        QVERIFY(!state.assignImportedBuffersVariableMaps(
            bitmap_cs,
            colors,
            { QSize(2, 2), QSize(3, 2) },
            { State::MapBuffer(4U, 0U), State::MapBuffer(6U, 0U) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            { },
            { State::ScreenColorMapBuffer(4U, 0x41U), State::ScreenColorMapBuffer(5U, 0x82U) }));
        QVERIFY(state.assignImportedBuffersVariableMaps(
            bitmap_cs,
            colors,
            { QSize(2, 2), QSize(3, 2) },
            { State::MapBuffer(4U, 0U), State::MapBuffer(6U, 0U) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            { },
            { State::ScreenColorMapBuffer { }, State::ScreenColorMapBuffer(6U, 0x82U) }));
        QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(2U));
        QCOMPARE(state.screenColorMapAt(0), nullptr);
        QVERIFY(state.screenColorMapAt(1) != nullptr);
    }

    // 8 & 9. Paint, flood fill, fill rect, transform region, clear, cut on mixed maps under ASan (Landmine #10).
    {
        State state(QString(), QSize(4, 4));
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(300);
        const int bitmap_bank = state.addCharsetBank(
            QStringLiteral("Bitmap"),
            -1,
            &bitmap_cs,
            0,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bitmap_bank, 1);
        state.addImportedMap(QSize(4, 4), State::MapBuffer(16U, 0U), { }, { }, QStringLiteral("Text"), 0);
        assert_sparse_invariants(state);

        for (const int map_index : { 0, 1 }) {
            state.setMapIndex(map_index);
            state.mapPaint(QPoint(0, 0), 5, false);
            state.mapFill(QPoint(1, 1), 2);
            state.mapFillRect(QRect(0, 0, 2, 2), 3);
            state.mapFillRectIncremental(QRect(2, 0, 2, 2), 1);
            state.mapFlipHorizontally(QRect(0, 0, 4, 4));
            state.mapFlipVertically(QRect(0, 0, 4, 4));
            state.mapScroll(QRect(0, 0, 4, 4), 1, 0);
            State::CopyRange range { };
            range.type = State::CopyRange::MAP;
            range.offset = 0;
            range.blockSize = 2;
            range.skip = 2;
            range.count = 2;
            state.cut(range);
            state.mapClear(0);
            assert_sparse_invariants(state);
        }
        while (state.getUndoStack()->canUndo()) {
            state.undo();
            assert_sparse_invariants(state);
        }
    }

    // 7. assignImportedBuffers & assignImportedBuffersVariableMaps preserve caller-supplied sparse
    //    screen_color_maps when targetMode is Text (Bank-0-Text + Bank-1-Bitmap import path, Landmine #9).
    {
        const State::CharsetBuffer text_cs = State::makeDefaultCharsetBuffer(256);
        const State::TileColorsBuffer text_tc = State::makeDefaultTileColorsBuffer(256);
        const State::ScreenColorMapBuffer plane1_uniform(16U, uint8_t { 0x6CU });

        State uniform_state;
        QVERIFY(uniform_state.assignImportedBuffers(
            text_cs,
            text_tc,
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }), State::MapBuffer(16U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_HIRES,
            { },
            { State::ScreenColorMapBuffer { }, plane1_uniform }));
        QCOMPARE(uniform_state.screenColorMaps().size(), size_t { 2U });
        QCOMPARE(uniform_state.screenColorMapAt(0), nullptr);
        QVERIFY(uniform_state.screenColorMapAt(1) != nullptr);
        QCOMPARE(uniform_state.screenColorMapAt(1)->size(), size_t { 16U });
        QCOMPARE(uniform_state.screenColorMapAt(1)->at(7), uint8_t { 0x6CU });

        const State::ScreenColorMapBuffer plane1_variable(12U, uint8_t { 0x9DU });
        State variable_state;
        QVERIFY(variable_state.assignImportedBuffersVariableMaps(
            text_cs,
            text_tc,
            { QSize(4, 4), QSize(4, 3) },
            { State::MapBuffer(16U, uint16_t { 0U }), State::MapBuffer(12U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_HIRES,
            { },
            { State::ScreenColorMapBuffer { }, plane1_variable }));
        QCOMPARE(variable_state.screenColorMaps().size(), size_t { 2U });
        QCOMPARE(variable_state.screenColorMapAt(0), nullptr);
        QVERIFY(variable_state.screenColorMapAt(1) != nullptr);
        QCOMPARE(variable_state.screenColorMapAt(1)->size(), size_t { 12U });
        QCOMPARE(variable_state.screenColorMapAt(1)->at(11), uint8_t { 0x9DU });
    }
}

void TestStateAndCommands::testPerBankQueriesSwitchingSignalsAndNoFlattening()
{
    State state(QString(), QSize(40, 25));

    // Build canonical 3-Bank Heterogeneous Fixture:
    // Bank 0: Bitmap Multicolor, PER_CHAR, 1x1 Formulaic, 600 chars
    // Bank 1: Text Multicolor, PER_CHAR_DEF, 2x2 Arbitrary, 120 metatiles
    // Bank 2: Text Hi-Res, GLOBAL, 1x1 Formulaic, 256 chars
    const State::CharsetBuffer bank0_cs = State::makeDefaultCharsetBuffer(600);
    const State::TileColorsBuffer bank0_tc = State::makeDefaultTileColorsBuffer(600);
    const State::TileScreenColorsBuffer bank0_tsc = State::makeDefaultTileScreenColorsBuffer(600);
    QVERIFY(state.assignImportedBuffers(
        bank0_cs,
        bank0_tc,
        QSize(40, 25),
        { State::MapBuffer(1000U, uint16_t { 0U }) },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bank0_tsc,
        { State::ScreenColorMapBuffer(1000U, uint8_t { 0x42U }) }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setCharScreenColorDirect(42, uint8_t { 0x91U });
    state.setTileScreenColorDirect(15, uint8_t { 0x73U });
    state.clearUndoStack();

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

    const int bank2 = state.addCharsetBank(
        QStringLiteral("HUD"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2, 2);

    state.addImportedMap(QSize(16, 10), State::MapBuffer(160U, 50U), { }, { }, QStringLiteral("Level 1"), bank1);
    state.addImportedMap(QSize(40, 25), State::MapBuffer(1000U, 10U), { }, { }, QStringLiteral("High Scores"), bank2);

    // Verify all ForBank / ForMap queries across all 3 banks regardless of active bank.
    state.setActiveBankIndex(2);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.characterModeForBank(2), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterModeForMap(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.characterModeForMap(1), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.characterModeForMap(2), State::CHARACTER_MODE_HIRES);
    QVERIFY(state.isBitmapModeForBank(0));
    QVERIFY(!state.isBitmapModeForBank(1));
    QVERIFY(!state.isBitmapModeForBank(2));
    QVERIFY(state.isBitmapModeForMap(0));
    QVERIFY(!state.isBitmapModeForMap(1));
    QVERIFY(!state.isBitmapModeForMap(2));
    QVERIFY(state.anyBankIsBitmapMode());
    QVERIFY(!state.anyBankIsExtendedColorMode());
    QCOMPARE(state.foregroundColorModeForBank(0), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(state.foregroundColorModeForBank(1), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.foregroundColorModeForBank(2), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(state.foregroundColorModeForMap(0), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(state.foregroundColorModeForMap(1), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.tilePropertiesForBank(0).size, QSize(1, 1));
    QCOMPARE(state.tilePropertiesForBank(1).size, QSize(2, 2));
    QCOMPARE(state.tilePropertiesForMap(1).size, QSize(2, 2));
    QVERIFY(!state.isArbitraryTileLayoutForBank(0));
    QVERIFY(state.isArbitraryTileLayoutForBank(1));
    QCOMPARE(state.activeCharCountForBank(0), 600);
    QCOMPARE(state.activeCharCountForBank(1), 256);
    QCOMPARE(state.maxCharsForBank(0), State::kMaxBitmapChars);
    QCOMPARE(state.maxCharsForBank(1), 256);
    QCOMPARE(state.maxAllowedTilesForBank(0), State::kMaxBitmapTiles);
    QCOMPARE(state.maxAllowedTilesForBank(1), State::kMaxArbitraryTiles);
    QCOMPARE(state.maxTilesForBank(0), 600);
    QCOMPARE(state.maxTilesForBank(1), 120);
    QCOMPARE(state.maxTilesForBank(2), 256);
    QCOMPARE(state.maxTilesAcrossBanks(), 600);
    QCOMPARE(state.maxTileWidthAcrossBanks(), 2);
    QCOMPARE(state.effectiveCharIndexForBank(0, 599), 599);
    QCOMPARE(state.getScreenColorForCharInBank(0, 42), uint8_t { 0x91U });
    QCOMPARE(state.getScreenColorForTileInBank(0, 15), uint8_t { 0x73U });

    // Add an ECM bank and verify anyBankIsExtendedColorMode() and effectiveCharIndexForBank().
    const int ecm_bank = state.addCharsetBank(
        QStringLiteral("ECM"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QVERIFY(state.anyBankIsExtendedColorMode());
    QCOMPARE(state.effectiveCharIndexForBank(ecm_bank, 0xC5), 0x05);

    // Signal emission discipline (Landmine #11): emit characterModeChanged ONLY when mode changes.
    const int bank_mc_2 = state.addCharsetBank(
        QStringLiteral("Gameplay2"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });

    state.setActiveBankIndex(0); // Bitmap MC
    QSignalSpy mode_spy(&state, &State::characterModeChanged);
    QSignalSpy tile_props_spy(&state, &State::tilePropertiesUpdated);
    QSignalSpy color_spy(&state, &State::colorPropertiesUpdated);

    state.setActiveBankIndex(1); // Bitmap MC -> Text MC: MUST emit characterModeChanged once!
    QCOMPARE(mode_spy.count(), 1);
    QCOMPARE(mode_spy.at(0).at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_MULTICOLOR);
    QVERIFY(tile_props_spy.count() >= 1);
    QVERIFY(color_spy.count() >= 1);

    mode_spy.clear();
    state.setActiveBankIndex(bank_mc_2); // Text MC -> Text MC (same mode): MUST NOT emit characterModeChanged!
    QCOMPARE(mode_spy.count(), 0);

    // No destructive flattening (Landmine #14): switching Bank 1 -> Bitmap Hi-Res leaves all other banks untouched.
    state.setActiveBankIndex(1);
    const int banks_before = state.bankCount();
    QCOMPARE(state.screenColorMapAt(1), nullptr);
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    QCOMPARE(state.bankCount(), banks_before);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_HIRES);
    QVERIFY(state.screenColorMapAt(1) != nullptr);
    QCOMPARE(state.screenColorMapAt(2), nullptr);
    QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x42);

    state.undo();
    QCOMPARE(state.bankCount(), banks_before);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.screenColorMapAt(1), nullptr);

    // Duplicating a bank with mode / tileProperties overrides must normalize every dependent buffer.
    {
        State dup_state(QString(), QSize(4, 4));
        const State::CharsetBuffer cs600 = State::makeDefaultCharsetBuffer(600);
        const State::TileColorsBuffer tc4096 = State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles);
        const State::TileScreenColorsBuffer tsc4096 = State::makeDefaultTileScreenColorsBuffer(State::kMaxBitmapTiles);
        std::vector<uint16_t> big_table(1500U, uint16_t { 550U });
        QVERIFY(dup_state.assignImportedBuffers(
            cs600,
            tc4096,
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1500 },
            big_table,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            tsc4096,
            { State::ScreenColorMapBuffer(16U, State::kDefaultScreenColor) }));
        dup_state.setCharMaterialDirect(590, 3U);
        dup_state.setTileTagDirect(1400, 2U);
        dup_state.setTileNameDirect(1400, QStringLiteral("HighTile"));

        // Case A: Duplicate 600-char / 1500-tile Bitmap Arbitrary bank -> Text Hi-Res override.
        const int dup_text = dup_state.addCharsetBank(
            QStringLiteral("DupToText"),
            0,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES);
        QCOMPARE(dup_text, 1);
        const State::CharsetBank text_bank = dup_state.captureCharsetBank(dup_text);
        QCOMPARE(text_bank.characterMode, State::CHARACTER_MODE_HIRES);
        QCOMPARE(text_bank.charset.size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
        QCOMPARE(text_bank.charColors.size(), size_t { 256U });
        QVERIFY(text_bank.charScreenColors.empty());
        QCOMPARE(text_bank.tileColors.size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(text_bank.tileScreenColors.size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(text_bank.tileProperties.layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(text_bank.tileProperties.tileCount, State::kMaxArbitraryTiles);
        QCOMPARE(text_bank.tileTable.size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(text_bank.tileTable[0], uint16_t { 255U });
        QVERIFY(text_bank.charMaterials.size() <= size_t { 256U });
        QVERIFY(text_bank.tileTags.size() <= static_cast<size_t>(State::kMaxArbitraryTiles));
        QVERIFY(text_bank.tileNames.size() <= static_cast<size_t>(State::kMaxArbitraryTiles));

        // Case B: Duplicate Text FORMULA_SHEET bank -> Bitmap Multicolor override (no tileProps override).
        const int sheet_bank = dup_state.addCharsetBank(
            QStringLiteral("SheetText"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(2, 2), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 });
        QCOMPARE(sheet_bank, 2);
        const int dup_bmp = dup_state.addCharsetBank(
            QStringLiteral("SheetToBmp"),
            sheet_bank,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(dup_bmp, 3);
        const State::CharsetBank bmp_bank = dup_state.captureCharsetBank(dup_bmp);
        QCOMPARE(bmp_bank.characterMode, State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(bmp_bank.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QVERIFY(State::isValidTileProperties(bmp_bank.tileProperties, bmp_bank.characterMode));
        QCOMPARE(bmp_bank.charScreenColors.size(), size_t { 256U });
        QCOMPARE(bmp_bank.tileColors.size(), static_cast<size_t>(State::kMaxBitmapTiles));
        QCOMPARE(bmp_bank.tileScreenColors.size(), static_cast<size_t>(State::kMaxBitmapTiles));
        QVERIFY(bmp_bank.tileTable.empty());

        // Case C: Duplicate Formulaic bank with Arbitrary tileProps override -> tileTable sized to tileCount * W * H.
        const int dup_arb = dup_state.addCharsetBank(
            QStringLiteral("FormulaToArb"),
            dup_bmp,
            nullptr,
            -1,
            -1,
            std::nullopt,
            std::nullopt,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 24 });
        QCOMPARE(dup_arb, 4);
        const State::CharsetBank arb_bank = dup_state.captureCharsetBank(dup_arb);
        QCOMPARE(arb_bank.tileProperties.layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(arb_bank.tileProperties.tileCount, 24);
        QCOMPARE(arb_bank.tileTable.size(), size_t { 24U * 4U });
    }
}

void TestStateAndCommands::testRoomBankCompatibilityPruningCellClampingAndDeleteBank()
{
    State state(QString(), QSize(4, 2));
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 100 }));
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2); // Room 0 = x:[0,1], Room 1 = x:[2,3]
    state.setRoomGridDirect(grid);
    state.clearUndoStack();

    // Bank 1: Compatible (same MC, PER_CHAR_DEF, 2x2; different layout & tileCount=200 allowed!).
    const int bank1_compat = state.addCharsetBank(
        QStringLiteral("Compat200"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 200 });
    // Bank 2: Different CharacterMode (Hi-Res).
    const int bank2_hires = state.addCharsetBank(
        QStringLiteral("HiRes2x2"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 100 });
    // Bank 3: Different ForegroundColorMode (GLOBAL).
    const int bank3_global = state.addCharsetBank(
        QStringLiteral("Global2x2"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 100 });
    // Bank 4: Different tile size (1x1).
    const int bank4_1x1 = state.addCharsetBank(
        QStringLiteral("MC1x1"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    // Bank 5: Bitmap MC 1x1.
    const int bank5_bitmap = state.addCharsetBank(
        QStringLiteral("Bitmap1x1"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });

    QVERIFY(state.isRoomBankCompatible(0, bank1_compat));
    QVERIFY(!state.isRoomBankCompatible(0, bank2_hires));
    QVERIFY(!state.isRoomBankCompatible(0, bank3_global));
    QVERIFY(!state.isRoomBankCompatible(0, bank4_1x1));
    QVERIFY(!state.isRoomBankCompatible(0, bank5_bitmap));

    // Incompatible setRoomBankOverride calls are no-ops.
    const int undo_before = state.getUndoStack()->count();
    for (const int bad_bank : { bank2_hires, bank3_global, bank4_1x1, bank5_bitmap }) {
        state.setRoomBankOverride(0, 1, bad_bank);
        QCOMPARE(state.roomBankOverride(1, 0), -1);
    }
    QCOMPARE(state.getUndoStack()->count(), undo_before);

    // Assign compatible Bank 1 to Room 1 and paint tile 180 inside Room 1.
    state.setRoomBankOverride(0, 1, bank1_compat);
    QCOMPARE(state.roomBankOverride(1, 0), bank1_compat);
    state.mapPaint(QPoint(2, 0), 180, false);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 180);

    // 1. Mode mutation pruning + room cell clamp + lossless undo.
    state.setActiveBankIndex(bank1_compat);
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.roomBankOverride(1, 0), -1);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 99);
    state.undo();
    QCOMPARE(state.characterModeForBank(bank1_compat), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.roomBankOverride(1, 0), bank1_compat);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 180);

    // 2. Foreground color mode mutation pruning + room cell clamp + lossless undo.
    state.setActiveBankIndex(bank1_compat);
    state.setForegroundColorMode(State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(state.roomBankOverride(1, 0), -1);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 99);
    state.undo();
    QCOMPARE(state.foregroundColorModeForBank(bank1_compat), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.roomBankOverride(1, 0), bank1_compat);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 180);

    // 3. Tile size mutation pruning + room cell clamp + lossless undo.
    state.setActiveBankIndex(bank1_compat);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(state.roomBankOverride(1, 0), -1);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 99);
    state.undo();
    QCOMPARE(state.tilePropertiesForBank(bank1_compat).size, QSize(2, 2));
    QCOMPARE(state.roomBankOverride(1, 0), bank1_compat);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 180);

    // 4. Map bank change ordering (Landmine #12): with activeRoomIndex == 1 (overridden to bank1_compat),
    //    switching Map 0 default bank to bank5_bitmap prunes RBNK BEFORE active-bank sync!
    state.setActiveRoomIndex(1);
    QCOMPARE(state.activeBankIndex(), bank1_compat);
    state.setMapBankIndex(0, bank5_bitmap);
    QCOMPARE(state.roomBankOverride(1, 0), -1);
    QCOMPARE(state.activeBankIndex(), bank5_bitmap);
    QVERIFY(state.screenColorMapAt(0) != nullptr);
    state.undo();
    QCOMPARE(state.mapBankIndex(0), 0);
    QCOMPARE(state.roomBankOverride(1, 0), bank1_compat);
    QCOMPARE(state.screenColorMapAt(0), nullptr);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 180);

    // 5. Delete bank referenced by RBNK erases override (no incompatible Bank 0 remap)
    //    and clamps remapped charCycles via ClampAnimationSetPerBank (Landmine #13).
    {
        State del_state(QString(), QSize(4, 2));
        // Bank 0: Bitmap MC 1x1 (256 chars)
        del_state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        State::RoomGridConfig del_grid;
        del_grid.enabled = true;
        del_grid.roomSize = QSize(2, 2);
        del_state.setRoomGridDirect(del_grid);

        // Bank 1: Text Hi-Res 1x1 (50 arbitrary tiles) — Map 1's default bank.
        const int b1_text = del_state.addCharsetBank(
            QStringLiteral("TextDefault"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 50 });
        // Bank 2: Compatible Text Hi-Res 1x1 (120 arbitrary tiles) — Room 1 override on Map 1.
        const int b2_room = del_state.addCharsetBank(
            QStringLiteral("TextRoom"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
        // Bank 3: Bitmap MC 600 chars with a charCycle on char 500.
        const State::CharsetBuffer big_bitmap = State::makeDefaultCharsetBuffer(600);
        const int b3_big_bitmap = del_state.addCharsetBank(
            QStringLiteral("BigBitmap"),
            -1,
            &big_bitmap,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });

        del_state.addImportedMap(QSize(4, 2), State::MapBuffer(8U, 10U), { }, { }, QStringLiteral("TextMap"), b1_text);
        del_state.setRoomBankOverride(1, 1, b2_room);
        del_state.mapPaint(QPoint(2, 0), 110, false);
        QCOMPARE(del_state.getTileIndexFromMap(1, QPoint(2, 0)), 110);

        vchar64::AnimationSet anims;
        vchar64::CharCycleAnimation high_cycle;
        high_cycle.name = QStringLiteral("HighCharCycle");
        high_cycle.charIndex = 500U;
        high_cycle.bankIndex = b3_big_bitmap;
        anims.charCycles.push_back(high_cycle);
        del_state.setAnimationSet(anims);
        QCOMPARE(del_state.animationSet().charCycles.size(), size_t { 1U });

        // Delete Bank 2 (Room 1 override): Room 1 must revert to Map 1's Text Bank 1 (NOT Bitmap Bank 0!)
        // and Room 1's cell 110 must clamp to Bank 1's max tile 49.
        del_state.deleteCharsetBank(b2_room);
        QCOMPARE(del_state.roomBankOverride(1, 1), -1);
        QCOMPARE(del_state.effectiveBankForRoom(1, 1), b1_text);
        QCOMPARE(del_state.getTileIndexFromMap(1, QPoint(2, 0)), 49);
        del_state.undo();
        QCOMPARE(del_state.roomBankOverride(1, 1), b2_room);
        QCOMPARE(del_state.getTileIndexFromMap(1, QPoint(2, 0)), 110);

        // Delete Bank 3 (BigBitmap 600 chars): its charCycle (char 500) remaps to Bank 0 (256 chars)
        // and MUST be dropped by ClampAnimationSetPerBank; undo restores it!
        del_state.deleteCharsetBank(b3_big_bitmap);
        QVERIFY(del_state.animationSet().charCycles.empty());
        del_state.undo();
        QCOMPARE(del_state.animationSet().charCycles.size(), size_t { 1U });
        QCOMPARE(del_state.animationSet().charCycles[0].charIndex, uint16_t { 500U });
        QCOMPARE(del_state.animationSet().charCycles[0].bankIndex, b3_big_bitmap);
    }
}

void TestStateAndCommands::testMapCellClampingAndKerningWidthAcrossHeterogeneousBanks()
{
    // 1. Formulaic room-override clamping while inspecting a smaller unrelated bank (Landmine #15).
    {
        State state(QString(), QSize(4, 2));
        const State::CharsetBuffer cs800 = State::makeDefaultCharsetBuffer(800);
        const State::CharsetBuffer cs600 = State::makeDefaultCharsetBuffer(600);
        QVERIFY(state.assignImportedBuffers(
            cs800,
            State::makeDefaultTileColorsBuffer(800),
            QSize(4, 2),
            { State::MapBuffer(8U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(800),
            { State::ScreenColorMapBuffer(8U, State::kDefaultScreenColor) }));
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2); // Room 0: x=0..1, Room 1: x=2..3
        state.setRoomGridDirect(grid);

        const int bank1_600 = state.addCharsetBank(
            QStringLiteral("Bmp600"),
            -1,
            &cs600,
            0,
            1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bank1_600, 1);
        const int bank2_small = state.addCharsetBank(
            QStringLiteral("SmallText"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 });
        QCOMPARE(bank2_small, 2);

        // Keep small Text Bank 2 active (Inspect mode) while editing Bitmap Map 0!
        state.setActiveBankIndex(bank2_small);
        QCOMPARE(state.maxTiles(), 64);

        state.mapPaint(QPoint(0, 0), 750, false);
        state.mapPaint(QPoint(2, 0), 750, false);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 750);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 599);

        state.mapFill(QPoint(1, 0), 780);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 0)), 780);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 0)), 599);

        state.mapFillRect(QRect(0, 1, 4, 1), 720);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), 720);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 1)), 599);
    }

    // 2. Kerning width preservation across 1x1 Bitmap + 2x2 Text banks (Landmine #16).
    {
        State state(QString(), QSize(4, 4));
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        const int bank1_2x2 = state.addCharsetBank(
            QStringLiteral("Font2x2"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 64 });
        QCOMPARE(bank1_2x2, 1);
        QCOMPARE(state.maxTileWidthAcrossBanks(), 2);

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.normalize(256, 16);
        kerning.glyphs[10].advanceWidth = 14U;
        state.setFontKerning(kerning);
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });

        // Switch active bank to 1x1 Bitmap Bank 0 and execute mode/tile/kerning/bank edits.
        state.setActiveBankIndex(0);
        state.setFontKerning(state.fontKerning());
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });

        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 128 });
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });
        state.tileAdd();
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });
        state.tileDelete(128);
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });

        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });
        state.undo();
        QCOMPARE(state.fontKerning().glyphs[10].advanceWidth, uint16_t { 14U });
    }
}

void TestStateAndCommands::testPerBankCommandsUndoRedoIsolation()
{
    // 1. SetColorCommand split-brain undo across Bitmap Bank 0 & Text Bank 1 (Landmine #17).
    {
        State state(QString(), QSize(4, 4));
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
        const int bank1 = state.addCharsetBank(
            QStringLiteral("TextMC"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_TILE,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        state.addImportedMap(QSize(4, 4), State::MapBuffer(16U, 0U), { }, { }, QStringLiteral("Map1"), bank1);
        state.setMapIndex(1);
        state.setActiveBankIndex(bank1);
        state.setColorForPen(State::PEN_FOREGROUND, 0x0DU, 3);
        state.setColorForPen(State::PEN_BACKGROUND, 0x04U);
        QCOMPARE(state.getColorForTileInBank(bank1, 3), 0x0D);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0x04);

        // Switch to Map 0 / Bitmap Bank 0 before undoing & redoing.
        state.setMapIndex(0);
        state.setActiveBankIndex(0);
        const int bank0_tile3_before = state.getColorForTileInBank(0, 3);
        state.undo(); // Undo PEN_BACKGROUND on Map 1 / Bank 1
        state.undo(); // Undo PEN_FOREGROUND on Tile 3 of Bank 1
        QCOMPARE(state.getColorForTileInBank(bank1, 3), static_cast<int>(State::TILE_COLORS_DEFAULT));
        QCOMPARE(state.getColorForTileInBank(0, 3), bank0_tile3_before);
        state.redo();
        state.redo();
        QCOMPARE(state.getColorForTileInBank(bank1, 3), 0x0D);
        QCOMPARE(state.getColorForTileInBank(0, 3), bank0_tile3_before);
    }

    // 2. All 7 map commands while inspecting an incompatible bank (Landmine #18).
    {
        State state(QString(), QSize(4, 4));
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_FOREGROUND, 0x05U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 0x0AU);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 0x03U);
        QVERIFY(state.replaceActiveMapDirect(
            QSize(4, 4),
            State::MapBuffer(16U, 0U),
            State::ColorMapBuffer(16U, State::TILE_COLORS_DEFAULT),
            State::ScreenColorMapBuffer(16U, State::kDefaultScreenColor)));
        const int bank_text = state.addCharsetBank(
            QStringLiteral("HUD"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        state.addImportedMap(QSize(4, 4), State::MapBuffer(16U, 0U), { }, { }, QStringLiteral("TextMap"), bank_text);
        state.clearUndoStack();

        // Case A: Bitmap Map 0 active while Text GLOBAL Bank 1 is inspected!
        state.setMapIndex(0);
        state.setActiveBankIndex(bank_text);

        state.mapPaint(QPoint(0, 0), 7, false);
        QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 0x05);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0xA3);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), static_cast<int>(State::kDefaultScreenColor));
        state.redo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0xA3);

        state.mapFill(QPoint(1, 1), 4);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), 0xA3);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 1)), static_cast<int>(State::kDefaultScreenColor));

        state.mapFillRect(QRect(1, 1, 2, 2), 8);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(2, 2)), 0xA3);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(2, 2)), static_cast<int>(State::kDefaultScreenColor));

        state.mapFillRectIncremental(QRect(0, 2, 2, 1), 10);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 2)), 0xA3);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(1, 2)), static_cast<int>(State::kDefaultScreenColor));

        state.mapClear(3);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(3, 3)), 0xA3);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(3, 3)), static_cast<int>(State::kDefaultScreenColor));

        State::MapCellEdit cell_edit;
        cell_edit.coord = QPoint(3, 0);
        cell_edit.tile = 9U;
        cell_edit.applyColor = true;
        cell_edit.color = 0x0EU;
        cell_edit.applyScreenColor = true;
        cell_edit.screenColor = 0x5CU;
        state.mapPaintCells({ cell_edit }, false, QStringLiteral("Stamp"));
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(3, 0)), 0x5C);
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(3, 0)), static_cast<int>(State::kDefaultScreenColor));

        state.screenColorMapPaint(QPoint(0, 0), uint8_t { 0x89U });
        State::CopyRange cut_range { };
        cut_range.type = State::CopyRange::MAP;
        cut_range.offset = 0;
        cut_range.blockSize = 1;
        cut_range.skip = 3;
        cut_range.count = 1;
        state.cut(cut_range);
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), static_cast<int>(State::kDefaultScreenColor));
        state.undo();
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x89);

        // Case B: Inverted — Text GLOBAL Map 1 active while Bitmap PER_CHAR Bank 0 is inspected!
        state.setMapIndex(1);
        state.setActiveBankIndex(0);
        state.mapPaint(QPoint(0, 0), 5, false);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        QCOMPARE(state.getColorFromMap(1, QPoint(0, 0)), static_cast<int>(State::TILE_COLORS_DEFAULT));
        state.undo();
        QCOMPARE(state.screenColorMapAt(1), nullptr);
    }

    // 3. AddCharsetBankCommand with assignToMap restores previous bank/cells/screen-color/room-overrides on undo (Landmine #20).
    {
        State state(QString(), QSize(4, 2));
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2);
        state.setRoomGridDirect(grid);
        const int bank1_text = state.addCharsetBank(
            QStringLiteral("Text1"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
        const int bank2_room = state.addCharsetBank(
            QStringLiteral("Text2"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 180 });
        state.addImportedMap(QSize(4, 2), State::MapBuffer(8U, 100U), { }, { }, QStringLiteral("Map1"), bank1_text);
        state.setRoomBankOverride(1, 1, bank2_room);
        state.mapPaint(QPoint(2, 0), 160, false);
        QCOMPARE(state.mapBankIndex(1), bank1_text);
        QCOMPARE(state.roomBankOverride(1, 1), bank2_room);
        QCOMPARE(state.screenColorMapAt(1), nullptr);

        // Add Bitmap bank assigned directly to Map 1!
        const int bmp_bank = state.addCharsetBank(
            QStringLiteral("AssignedBitmap"),
            -1,
            nullptr,
            /*assignToMap=*/1,
            /*assignToRoom=*/-1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 30 });
        QCOMPARE(state.mapBankIndex(1), bmp_bank);
        QVERIFY(state.screenColorMapAt(1) != nullptr);
        QCOMPARE(state.roomBankOverride(1, 1), -1);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 29);

        // Undo must restore Map 1's bank to bank1_text (NOT Bank 0!), cells, empty screen color plane, and Room 1 override!
        state.undo();
        QCOMPARE(state.mapBankIndex(1), bank1_text);
        QCOMPARE(state.roomBankOverride(1, 1), bank2_room);
        QCOMPARE(state.screenColorMapAt(1), nullptr);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 100);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(2, 0)), 160);

        // Redo reapplies cleanly.
        state.redo();
        QCOMPARE(state.mapBankIndex(1), bmp_bank);
        QVERIFY(state.screenColorMapAt(1) != nullptr);
        QCOMPARE(state.roomBankOverride(1, 1), -1);
    }

    // 4. ReplaceTilesetCommand / TilesetSnapshot on Bitmap bank restores tileScreenColors, charScreenColors, roomBankOverrides (Landmine #20).
    {
        State state(QString(), QSize(4, 2));
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2);
        state.setRoomGridDirect(grid);
        const int compat_bmp = state.addCharsetBank(
            QStringLiteral("CompatBmp"),
            0,
            nullptr,
            0,
            1);
        QCOMPARE(state.roomBankOverride(1, 0), compat_bmp);
        state.setActiveBankIndex(0);
        state.setTileScreenColorDirect(2, uint8_t { 0xD2U });
        state.setCharScreenColorDirect(5, uint8_t { 0x8EU });

        const State::TileProperties next_props { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 };
        const std::vector<uint16_t> next_table(16U * 4U, uint16_t { 1U });
        const State::ForegroundColorMode next_fg = State::FOREGROUND_COLOR_GLOBAL;
        state.replaceTileset(next_props, next_table, nullptr, nullptr, &next_fg);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.roomBankOverride(1, 0), -1); // Pruned because tile size changed 1x1 -> 2x2

        state.undo();
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(state.getScreenColorForTile(2), uint8_t { 0xD2U });
        QCOMPARE(state.getScreenColorForChar(5), uint8_t { 0x8EU });
        QCOMPARE(state.roomBankOverride(1, 0), compat_bmp);
    }

    // 5. FullAssetSnapshot cross-mode bank-switch undo emits characterModeChanged,
    //    tilePropertiesUpdated, and multicolorModeToggled (Landmine #11).
    {
        State state(QString(), QSize(4, 4));
        State::CharsetBuffer bmp_cs = State::makeDefaultCharsetBuffer(256);
        bmp_cs[0] = 0xAAU;
        bmp_cs[8] = 0x55U;
        QVERIFY(state.assignImportedBuffers(
            bmp_cs,
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(State::kMaxBitmapTiles),
            { State::ScreenColorMapBuffer(16U, State::kDefaultScreenColor) }));
        const int bank_text = state.addCharsetBank(
            QStringLiteral("Text2x2"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
        QCOMPARE(bank_text, 1);
        state.clearUndoStack();

        state.setActiveBankIndex(0);
        state.swapChars(0, 1);
        QCOMPARE(state.charset()[0], uint8_t { 0x55U });
        QCOMPARE(state.charset()[8], uint8_t { 0xAAU });

        // Switch to Text Hi-Res 2x2 Bank 1, then undo swapChars (FullAssetSnapshot).
        state.setActiveBankIndex(bank_text);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));

        QSignalSpy bank_spy(&state, &State::activeBankChanged);
        QSignalSpy mode_spy(&state, &State::characterModeChanged);
        QSignalSpy tile_props_spy(&state, &State::tilePropertiesUpdated);
        QSignalSpy mc_spy(&state, &State::multicolorModeToggled);

        state.undo();
        QCOMPARE(state.activeBankIndex(), 0);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.charset()[0], uint8_t { 0xAAU });
        QCOMPARE(state.charset()[8], uint8_t { 0x55U });
        QCOMPARE(bank_spy.count(), 1);
        QCOMPARE(mode_spy.count(), 1);
        QCOMPARE(mode_spy.at(0).at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(tile_props_spy.count(), 1);
        QVERIFY(mc_spy.count() >= 1);
    }
}

void TestStateAndCommands::testDocumentImageRendererTileAtlasAndCharsetCacheCrossBankIsolation()
{
    const int saved_palette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State state(QString(), QSize(4, 2));
    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 5U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 2U);

    // Bank 0: Bitmap Multicolor, PER_CHAR, 1x1 Formulaic, 600 chars.
    // Put distinctive 2-bit multicolor pixels (01, 10, 11) in char 500 (> 256!).
    State::CharsetBuffer bmp_charset = State::makeDefaultCharsetBuffer(600);
    std::fill_n(bmp_charset.data() + 500U * 8U, 8U, uint8_t { 0xE4U }); // 11 10 01 00
    std::fill_n(bmp_charset.data() + 1U * 8U, 8U, uint8_t { 0xFFU }); // 11 11 11 11
    State::TileColorsBuffer bmp_tile_colors = State::makeDefaultTileColorsBuffer(600);
    State::TileScreenColorsBuffer bmp_screen_colors = State::makeDefaultTileScreenColorsBuffer(600);
    State::MapBuffer map0(8U, uint16_t { 1U });
    map0[0] = 500U;
    State::ColorMapBuffer map0_colors(8U, uint8_t { 14U }); // cmx_lo = 14 (light blue)
    State::ScreenColorMapBuffer map0_screen(8U, State::packScreenColor(3U, 9U)); // vmx_hi=3, vmx_lo=9
    QVERIFY(state.assignImportedBuffers(
        bmp_charset,
        bmp_tile_colors,
        QSize(4, 2),
        { map0 },
        { map0_colors },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 600 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bmp_screen_colors,
        { map0_screen }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    // Bank 1: Text Hi-Res, PER_CHAR_DEF, 2x2 Arbitrary, 40 metatiles (256 chars).
    const int bank1 = state.addCharsetBank(
        QStringLiteral("Text2x2"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 40 });
    QCOMPARE(bank1, 1);
    state.setActiveBankIndex(bank1);
    {
        State::CharsetBuffer text_charset = State::makeDefaultCharsetBuffer(256);
        std::fill_n(text_charset.data() + 10U * 8U, 8U, uint8_t { 0xAAU });
        state.setCharsetBytes(text_charset.data(), text_charset.size());
        state.setTileCharIndex(3, 0, 0, 10, false);
        state.setColorForPenForChar(State::PEN_FOREGROUND, 1, 10);
    }

    // Bank 2: Extended Color Mode (ECM, 64 physical chars, 256 logical sheet).
    const int bank2_ecm = state.addCharsetBank(
        QStringLiteral("EcmBank"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2_ecm, 2);

    // 1. Capture baseline Bank 0 renders while Bank 0 is active.
    state.setActiveBankIndex(0);
    const QImage baseline_map0 = DocumentImageRenderer::renderMap(state, 0);
    const QImage baseline_tileset0 = DocumentImageRenderer::renderTileset(state, false, 0);
    const QImage baseline_charset0 = DocumentImageRenderer::renderCharset(state, false, -1, 32, -1, 0);
    QImage baseline_glyph0(8, 8, QImage::Format_ARGB32);
    baseline_glyph0.fill(0);
    DocumentImageRenderer::drawCharGlyphToImage(
        state,
        baseline_glyph0,
        0,
        0,
        state.getCharsetBufferForBank(0).data() + 500U * 8U,
        500,
        500,
        0,
        QPoint(0, 0),
        0);
    const QRgb baseline_sample0 = DocumentImageRenderer::sampleTileCenterPixel(
        state, 500, QPoint(0, 0), true, Palette::getColor(0).rgb());
    QImage baseline_micro0(1, 1, QImage::Format_ARGB32);
    DocumentImageRenderer::rasterizeTileMicroThumbnail(
        state,
        baseline_micro0,
        500,
        1,
        1,
        14,
        static_cast<int>(State::packScreenColor(3U, 9U)),
        Palette::getColor(0).rgb(),
        -1,
        0);

    // Verify char 500 rendered non-blank Bitmap Multicolor pixels (cmx_lo=14, vmx_lo=9, vmx_hi=3).
    QCOMPARE(baseline_map0.size(), QSize(4 * 8, 2 * 8));
    QCOMPARE(baseline_map0.pixel(0, 0), Palette::getColor(14).rgba()); // bits 11 -> cmx_lo (14)
    QCOMPARE(baseline_map0.pixel(2, 0), Palette::getColor(9).rgba()); // bits 10 -> vmx_lo (9)
    QCOMPARE(baseline_map0.pixel(4, 0), Palette::getColor(3).rgba()); // bits 01 -> vmx_hi (3)
    QCOMPARE(baseline_map0.pixel(6, 0), Palette::getColor(0).rgba()); // bits 00 -> bg (0)

    // 2. Switch active bank to Bank 1 (Text Hi-Res 2x2, 256 chars) and re-render Bank 0!
    state.setActiveBankIndex(bank1);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), baseline_map0);
    QCOMPARE(DocumentImageRenderer::renderTileset(state, false, 0), baseline_tileset0);
    QCOMPARE(DocumentImageRenderer::renderCharset(state, false, -1, 32, -1, 0), baseline_charset0);
    QImage cross_glyph0(8, 8, QImage::Format_ARGB32);
    cross_glyph0.fill(0);
    DocumentImageRenderer::drawCharGlyphToImage(
        state,
        cross_glyph0,
        0,
        0,
        state.getCharsetBufferForBank(0).data() + 500U * 8U,
        500,
        500,
        0,
        QPoint(0, 0),
        0);
    QCOMPARE(cross_glyph0, baseline_glyph0);
    QCOMPARE(
        DocumentImageRenderer::sampleTileCenterPixel(
            state, 500, QPoint(0, 0), true, Palette::getColor(0).rgb()),
        baseline_sample0);
    QImage cross_micro0(1, 1, QImage::Format_ARGB32);
    DocumentImageRenderer::rasterizeTileMicroThumbnail(
        state,
        cross_micro0,
        500,
        1,
        1,
        14,
        static_cast<int>(State::packScreenColor(3U, 9U)),
        Palette::getColor(0).rgb(),
        -1,
        0);
    QCOMPARE(cross_micro0, baseline_micro0);

    // 3. TileAtlasCache isolation: sync explicitly to Bank 0 while Bank 1 is active, and vice versa.
    TileAtlasCache atlas_cache;
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false, 0));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false, bank1));
    atlas_cache.sync(state, -1, 0);
    QVERIFY(!atlas_cache.atlasImage().isNull());
    QCOMPARE(atlas_cache.sourceRectForTile(500).size(), QSize(8, 8));
    QImage expected_tile500(8, 8, QImage::Format_ARGB32_Premultiplied);
    DocumentImageRenderer::drawTileToImage(state, expected_tile500, 0, 0, 500, 1, 1, false, -1, -1, -1, 0);
    QCOMPARE(atlas_cache.atlasImage().copy(atlas_cache.sourceRectForTile(500)), expected_tile500);

    // Dirtying char 500 (> 256!) on the Bank 0 atlas while Text Bank 1 is active must mark tile 500 dirty.
    atlas_cache.markTilesDirtyForChars(500, 1, state);
    QVERIFY(atlas_cache.isTileDirty(500));

    // Sync to Bank 1 (2x2 Text Hi-Res) while Bank 0 (1x1 Bitmap) is active.
    state.setActiveBankIndex(0);
    atlas_cache.sync(state, -1, bank1);
    QVERIFY(!atlas_cache.atlasImage().isNull());
    QCOMPARE(atlas_cache.sourceRectForTile(3).size(), QSize(16, 16));
    QImage expected_tile3(16, 16, QImage::Format_ARGB32_Premultiplied);
    DocumentImageRenderer::drawTileToImage(state, expected_tile3, 0, 0, 3, 2, 2, false, -1, -1, -1, bank1);
    QCOMPARE(atlas_cache.atlasImage().copy(atlas_cache.sourceRectForTile(3)), expected_tile3);

    // 4. CharsetImageCache rebuilds cleanly across Bitmap (600 chars) <-> Text (256 chars) <-> ECM (256 logical).
    CharsetImageCache charset_cache;
    state.setActiveBankIndex(0);
    const QImage bmp_sheet = charset_cache.sync(state);
    QVERIFY(charset_cache.lastSyncRebuilt());
    QCOMPARE(bmp_sheet.size(), QSize(32 * 8, ((600 + 31) / 32) * 8));

    state.setActiveBankIndex(bank1);
    const QImage text_sheet = charset_cache.sync(state);
    QVERIFY(charset_cache.lastSyncRebuilt());
    QCOMPARE(text_sheet.size(), QSize(32 * 8, 8 * 8));

    state.setActiveBankIndex(bank2_ecm);
    const QImage ecm_sheet = charset_cache.sync(state);
    QVERIFY(charset_cache.lastSyncRebuilt());
    QCOMPARE(ecm_sheet.size(), QSize(32 * 8, 8 * 8));

    Palette::setActivePalette(saved_palette);
}

void TestStateAndCommands::testRoomOverridePruneBeforeClampOnModeSwitchAndReplaceTileset()
{
    // 1. State::_setCharacterMode must prune incompatible room overrides BEFORE
    //    clamping Bitmap->Text map cells belonging to `_activeBankIndex`.
    {
        State state(QString(), QSize(16, 8));
        State::MapBuffer map0(16U * 8U, uint16_t { 0U });
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(600),
            State::makeDefaultTileColorsBuffer(600),
            QSize(16, 8),
            { map0 },
            { State::ColorMapBuffer(16U * 8U, uint8_t { 14U }) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 600 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(600),
            { State::ScreenColorMapBuffer(16U * 8U, State::packScreenColor(5U, 7U)) }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

        // Add Map 1 (8x8) and Bank 1 (Bitmap MC, PER_CHAR, 1x1 Formulaic, 600 chars)
        // assigned as Map 1's default bank.
        state.mapAdd();
        state.setActiveMapSize(QSize(8, 8));
        const int bank1 = state.addCharsetBank(
            QStringLiteral("BitmapAlt"),
            0,
            nullptr,
            1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 600 });
        QCOMPARE(bank1, 1);

        // Configure 8x8 rooms on Map 0 (Room 0 = [0..7,0..7], Room 1 = [8..15,0..7])
        // and override Room 0 to Bank 1.
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(8, 8);
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(0, 0, bank1);
        QCOMPARE(state.roomBankOverride(0, 0), bank1);

        // Paint high Bitmap tile indices (> 255) in Room 0 (Bank 1 override),
        // Room 1 (Bank 0 default), and Map 1 (Bank 1 default).
        state.setMapIndex(0);
        state.mapPaint(QPoint(0, 0), 500, false);
        state.mapPaint(QPoint(8, 0), 450, false);
        state.setMapIndex(1);
        state.mapPaint(QPoint(0, 0), 520, false);
        state.clearUndoStack();

        // 1A: Switch Bank 1 (Room 0 override) from Bitmap MC (600) to Text MC (256).
        // Room 0 reverts to Map 0's default Bank 0 (600 tiles) and MUST preserve tile 500;
        // Map 1 (default Bank 1) MUST clamp tile 520 -> 255.
        state.setActiveBankIndex(bank1);
        state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.characterModeForBank(bank1), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.effectiveBankForCell(QPoint(0, 0), 0), 0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 500);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 450);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 255);
        QVERIFY(state.screenColorMapAt(0) != nullptr);
        QCOMPARE(state.screenColorMapAt(1), nullptr);

        // Lossless Ctrl+Z undo and Ctrl+Y redo.
        state.undo();
        QCOMPARE(state.characterModeForBank(bank1), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.activeCharCountForBank(bank1), 600);
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 500);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 450);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 520);
        QVERIFY(state.screenColorMapAt(1) != nullptr);

        state.redo();
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 500);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 255);

        // Undo back to clean baseline for 1B.
        state.undo();
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 500);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 520);

        // 1B: Switch Bank 0 (Map 0 default) from Bitmap MC (600) to Text MC (256).
        // Room 0's Bitmap Bank 1 override is pruned and its reverted cell 500 MUST
        // be clamped to Bank 0's new Text limit (255), while Map 1 (Bank 1) stays 520.
        state.setActiveBankIndex(0);
        state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 255);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 255);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 520);
        QCOMPARE(state.screenColorMapAt(0), nullptr);
        QVERIFY(state.screenColorMapAt(1) != nullptr);

        state.undo();
        QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 500);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 450);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 520);
        QVERIFY(state.screenColorMapAt(0) != nullptr);

        state.redo();
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 255);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 255);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 520);
    }

    // 2. State::replaceTileset must clamp `after.maps` using pruned `after.roomBankOverrides`
    //    (not stale `this->_roomBankOverrides`) so a reverted Room 0 keeps valid Bank 0 tiles.
    {
        State state(QString(), QSize(16, 8));
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        const State::TileProperties props_2x2_100 { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 100 };
        QVERIFY(state.setTilePropertiesDirect(props_2x2_100));

        state.mapAdd();
        state.setActiveMapSize(QSize(8, 8));
        const int bank1 = state.addCharsetBank(
            QStringLiteral("Bank1Arb"),
            0,
            nullptr,
            1,
            -1,
            State::CHARACTER_MODE_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR_DEF,
            props_2x2_100);
        QCOMPARE(bank1, 1);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(8, 8);
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(0, 0, bank1);

        state.setMapIndex(0);
        state.mapPaint(QPoint(0, 0), 80, false); // Room 0 (Bank 1 override)
        state.mapPaint(QPoint(8, 0), 90, false); // Room 1 (Bank 0 default)
        state.setMapIndex(1);
        state.mapPaint(QPoint(0, 0), 75, false); // Map 1 (Bank 1 default)
        state.clearUndoStack();

        const State::TileProperties props_1x1_20 { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 20 };
        std::vector<uint16_t> table_1x1_20(20U, uint16_t { 0U });
        for (uint16_t i = 0U; i < 20U; ++i) {
            table_1x1_20[i] = i;
        }

        // 2A: Replace Bank 1 tileset with 1x1, 20 tiles. Room 0 reverts to Bank 0 (100 tiles)
        // and MUST keep tile 80 unclamped, while Map 1 (Bank 1) clamps 75 -> 0.
        state.setActiveBankIndex(bank1);
        state.replaceTileset(props_1x1_20, table_1x1_20);
        QCOMPARE(state.tilePropertiesForBank(bank1).size, QSize(1, 1));
        QCOMPARE(state.maxTilesForBank(bank1), 20);
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 80);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 90);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 0);

        state.undo();
        QCOMPARE(state.tilePropertiesForBank(bank1).size, QSize(2, 2));
        QCOMPARE(state.maxTilesForBank(bank1), 100);
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 80);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 90);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 75);

        state.redo();
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 80);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 0);

        // Undo back to baseline and verify 2B: replacing Bank 0 (Map 0 default) with 1x1, 20 tiles
        // prunes Room 0's override and clamps both Room 0 and Room 1 cells into [0, 19].
        state.undo();
        state.setActiveBankIndex(0);
        state.replaceTileset(props_1x1_20, table_1x1_20);
        QCOMPARE(state.roomBankOverride(0, 0), -1);
        QVERIFY(state.getTileIndexFromMap(0, QPoint(0, 0)) < 20);
        QVERIFY(state.getTileIndexFromMap(0, QPoint(8, 0)) < 20);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 75);

        state.undo();
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 80);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(8, 0)), 90);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), 75);
    }
}

void TestStateAndCommands::testInterleavedFormulaicOverflowCharMapsToContainingTile()
{
    State state;

    // Issue #45: 1x2 interleaved=64 has 128 tiles; tiles 0..63 cover chars
    // (0,64)..(63,127) and tiles 64..127 cover chars (64,128)..(127,191).
    // Selecting chars 128..191 must map to tiles 64..127 (which actually
    // contain them), not wrap modulo 64 onto tiles 0..63.
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(1, 2), 64, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.maxTiles(), 128);
    QCOMPARE(state.getTileIndexFromCharIndex(0), 0);
    QCOMPARE(state.getTileIndexFromCharIndex(64), 0);
    QCOMPARE(state.getTileIndexFromCharIndex(128), 64);
    QCOMPARE(state.getTileIndexFromCharIndex(191), 127);
    QCOMPARE(state.getTileCharIndex(64, 0, 1), 128);
    QCOMPARE(state.getTileCharIndex(127, 0, 1), 191);

    // 2x2 interleaved=32 has 64 tiles; tiles 32..63 contain chars 128..159 on plane 3.
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 32, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.maxTiles(), 64);
    QCOMPARE(state.getTileIndexFromCharIndex(128), 32);
    QCOMPARE(state.getTileIndexFromCharIndex(159), 63);
    QCOMPARE(state.getTileCharIndex(32, 1, 1), 128);
    QCOMPARE(state.getTileCharIndex(63, 1, 1), 159);

    // Non-overlapping 1x2 interleaved=128 stays unchanged.
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(1, 2), 128, State::TILE_LAYOUT_FORMULA, 0 }));
    QCOMPARE(state.getTileIndexFromCharIndex(5), 5);
    QCOMPARE(state.getTileIndexFromCharIndex(133), 5);
}

void TestStateAndCommands::testWave1ACoreStateAndCommandRegressions()
{
    // P1-1 & swapTiles() bool return: reject overlapping interleaved Formulaic tile swaps
    // where a third tile shares touched physical chars; accept disjoint swaps.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 2), 64, State::TILE_LAYOUT_FORMULA, 0 }));
        State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
        seeded[64U * 8U] = 0xAAU;
        seeded[65U * 8U] = 0x55U;
        state.setCharsetBytes(seeded.data(), seeded.size());
        state.clearUndoStack();

        // Tiles 0 and 1 touch chars 64 and 65, which also belong to tiles 64 and 65.
        QVERIFY(!state.swapTiles(0, 1));
        QCOMPARE(state.getUndoStack()->count(), 0);
        QCOMPARE(state.charset()[64U * 8U], uint8_t { 0xAAU });
        QCOMPARE(state.charset()[65U * 8U], uint8_t { 0x55U });

        // Non-overlapping 1x2 interleaved=128 allows swapping tile 0 and tile 1.
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 2), 128, State::TILE_LAYOUT_FORMULA, 0 }));
        state.clearUndoStack();
        QVERIFY(!state.swapTiles(0, 0));
        QVERIFY(!state.swapTiles(-1, 1));
        QVERIFY(state.swapTiles(0, 1));
        QCOMPARE(state.getUndoStack()->count(), 1);
    }

    // P1-2, P1-3, P2-6: multi-bank FontKerning preservation on _insertCharsetBank,
    // _charShiftSlot, and ECM _swapChars (higher-bank kerning pairs >= 256 survive).
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.resize(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.normalize(256, 8);
        state.setFontKerningDirect(kerning);
        state.clearUndoStack();

        // P2-6: adding a 512-tile Bitmap bank grows _fontKerning and emits fontKerningUpdated().
        QSignalSpy kerning_spy(&state, &State::fontKerningUpdated);
        const State::CharsetBuffer bitmap_cs = State::makeDefaultCharsetBuffer(512);
        const int bank1 = state.addCharsetBank(
            QStringLiteral("Bitmap512"),
            -1,
            &bitmap_cs,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bank1, 1);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 512U });
        QVERIFY(kerning_spy.count() >= 1);

        // Seed distinct higher-bank kerning glyph metrics and pair (258, 322)
        // (note 258 & 0x3F == 2 and 322 & 0x3F == 2 in ECM!).
        vchar64::FontKerningTable multi_kerning = state.fontKerning();
        multi_kerning.glyphs[258] = vchar64::GlyphSpacingMetric { 1, 5U, U'W' };
        multi_kerning.glyphs[322] = vchar64::GlyphSpacingMetric { 2, 6U, U'X' };
        multi_kerning.setPairDelta(258U, 322U, -3);
        state.setFontKerningDirect(multi_kerning);
        state.setActiveBankIndex(0);
        state.clearUndoStack();

        // P1-3: ECM swapChars(2, 5) must NOT truncate higher-bank pair (258, 322).
        QVERIFY(state.swapChars(2, 5));
        QCOMPARE(state.fontKerning().glyphs[258], (vchar64::GlyphSpacingMetric { 1, 5U, U'W' }));
        QCOMPARE(state.fontKerning().glyphs[322], (vchar64::GlyphSpacingMetric { 2, 6U, U'X' }));
        QCOMPARE(state.fontKerning().pairDelta(258U, 322U), int16_t { -3 });
        state.undo();
        QCOMPARE(state.fontKerning().pairDelta(258U, 322U), int16_t { -3 });

        // P1-2: charInsertAt / charDeleteAt on Bank 0 (256 tiles) must identity-preserve
        // higher-bank [256, 512) glyph metrics and kerning pairs.
        state.charInsertAt(2);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 512U });
        QCOMPARE(state.fontKerning().glyphs[258], (vchar64::GlyphSpacingMetric { 1, 5U, U'W' }));
        QCOMPARE(state.fontKerning().glyphs[322], (vchar64::GlyphSpacingMetric { 2, 6U, U'X' }));
        QCOMPARE(state.fontKerning().pairDelta(258U, 322U), int16_t { -3 });
        state.undo();
        QCOMPARE(state.fontKerning().pairDelta(258U, 322U), int16_t { -3 });
    }

    // P2-1: ClearRoomBankOverridesCommand batches clearing all room overrides into one
    // undo command and emits roomBankOverridesUpdated, mapContentUpdated, contentsChanged once.
    {
        State state(QString(), QSize(16, 8));
        const State::TileProperties props_300 { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 };
        const int bank1 = state.addCharsetBank(
            QStringLiteral("Arb300"),
            0,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            props_300);
        QCOMPARE(bank1, 1);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(8, 8);
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(0, 0, bank1);
        state.setRoomBankOverride(0, 1, bank1);
        state.mapPaint(QPoint(1, 1), 280, false);
        state.mapPaint(QPoint(9, 2), 290, false);
        state.clearUndoStack();

        QSignalSpy room_bank_spy(&state, &State::roomBankOverridesUpdated);
        QSignalSpy map_content_spy(&state, &State::mapContentUpdated);
        QSignalSpy contents_spy(&state, &State::contentsChanged);

        state.clearRoomBankOverridesForMap(0);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(room_bank_spy.count(), 1);
        QCOMPARE(map_content_spy.count(), 1);
        QCOMPARE(contents_spy.count(), 1);
        QVERIFY(!state.hasRoomBankOverrides(0));
        QCOMPARE(state.mapAt(0)[1U * 16U + 1U], uint16_t { 255U });
        QCOMPARE(state.mapAt(0)[2U * 16U + 9U], uint16_t { 255U });

        state.undo();
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.roomBankOverride(1, 0), bank1);
        QCOMPARE(state.mapAt(0)[1U * 16U + 1U], uint16_t { 280U });
        QCOMPARE(state.mapAt(0)[2U * 16U + 9U], uint16_t { 290U });

        state.redo();
        QVERIFY(!state.hasRoomBankOverrides(0));
        QCOMPARE(state.mapAt(0)[1U * 16U + 1U], uint16_t { 255U });
        QCOMPARE(state.mapAt(0)[2U * 16U + 9U], uint16_t { 255U });
    }

    // P2-3: removing or pruning a room override while Room Grid is disabled still clamps
    // affected cells (both in-range room rect and out-of-range fallback sweep).
    {
        State state(QString(), QSize(16, 8));
        const State::TileProperties props_300 { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 };
        const int bank1 = state.addCharsetBank(
            QStringLiteral("Arb300"),
            0,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            props_300);
        QCOMPARE(bank1, 1);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(8, 8);
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(0, 1, bank1);
        state.mapPaint(QPoint(9, 1), 290, false);
        const size_t target_cell = 1U * 16U + 9U;
        QCOMPARE(state.mapAt(0)[target_cell], uint16_t { 290U });

        // Disable Room Grid while keeping roomSize=(8, 8): removing Room 1 clamps raw cell -> 255.
        grid.enabled = false;
        state.setRoomGridDirect(grid);
        state.clearUndoStack();
        state.setRoomBankOverride(0, 1, -1);
        QCOMPARE(state.mapAt(0)[target_cell], uint16_t { 255U });
        state.undo();
        QCOMPARE(state.mapAt(0)[target_cell], uint16_t { 290U });

        // Shrink room grid count so Room 1 is out-of-range while Room Grid is OFF:
        // fallback sweep clamps uncovered cell -> 255.
        grid.roomSize = QSize(16, 8);
        state.setRoomGridDirect(grid);
        state.clearUndoStack();
        state.setRoomBankOverride(0, 1, -1);
        QCOMPARE(state.mapAt(0)[target_cell], uint16_t { 255U });
        state.undo();
        QCOMPARE(state.mapAt(0)[target_cell], uint16_t { 290U });
    }

    // P2-4: switching into FOREGROUND_COLOR_PER_CHAR emits mapContentUpdated().
    {
        State state;
        state.clearUndoStack();
        QSignalSpy map_content_spy(&state, &State::mapContentUpdated);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(map_content_spy.count(), 1);
    }

    // P2-5: _swapChars keeps _tileIndex in sync (or refreshes PER_TILE FG pen) and
    // _swapTiles keeps _charIndex in sync with _tileIndex.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setCharIndex(2);
        QCOMPARE(state.getTileIndex(), 2);
        state.clearUndoStack();

        QSignalSpy tile_idx_spy(&state, &State::tileIndexUpdated);
        QVERIFY(state.swapChars(2, 5));
        QCOMPARE(state.getCharIndex(), 5);
        QCOMPARE(state.getTileIndex(), 5);
        QCOMPARE(tile_idx_spy.count(), 1);
        QCOMPARE(tile_idx_spy.at(0).at(0).toInt(), 5);

        // Swapping unrelated chars keeps _tileIndex steady and emits colorPropertiesUpdated(PEN_FOREGROUND).
        tile_idx_spy.clear();
        QSignalSpy color_spy(&state, &State::colorPropertiesUpdated);
        QVERIFY(state.swapChars(10, 11));
        QCOMPARE(tile_idx_spy.count(), 0);
        QVERIFY(color_spy.count() >= 1);
        QCOMPARE(color_spy.at(0).at(0).toInt(), static_cast<int>(State::PEN_FOREGROUND));

        // _swapTiles in 2x2 Formulaic updates _charIndex and emits charIndexUpdated().
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setTileIndex(1);
        QCOMPARE(state.getCharIndex(), 4);
        state.clearUndoStack();

        QSignalSpy char_idx_spy(&state, &State::charIndexUpdated);
        QVERIFY(state.swapTiles(1, 2));
        QCOMPARE(state.getTileIndex(), 2);
        QCOMPARE(state.getCharIndex(), 8);
        QCOMPARE(char_idx_spy.count(), 1);
        QCOMPARE(char_idx_spy.at(0).at(0).toInt(), 8);
    }

    // P2-7: pasting Bitmap CHARS payload with charScreenColors into Text mode does not
    // allocate _charScreenColors.
    {
        State state;
        QVERIFY(!state.isBitmapMode());
        QVERIFY(state.charScreenColors().empty());

        ClipboardPayload payload { };
        payload.type = State::CopyRange::CHARS;
        payload.offset = 0;
        payload.blockSize = 1;
        payload.skip = 0;
        payload.count = 1;
        payload.charset.assign(8U, uint8_t { 0x3CU });
        payload.charScreenColors = { uint8_t { 0x72U } };

        state.paste(3, payload);
        QVERIFY(state.charScreenColors().empty());
        QCOMPARE(state.charset()[3U * 8U], uint8_t { 0x3CU });
    }

    // P2-8: pasting a map payload without screen colors into a non-PER_CHAR Bitmap map
    // preserves dormant per-cell Screen RAM.
    {
        State state;
        const State::CharsetBuffer cs = State::makeDefaultCharsetBuffer(256);
        const State::TileColorsBuffer tc = State::makeDefaultTileColorsBuffer(256);
        const State::ScreenColorMapBuffer dormant_screen(16U, uint8_t { 0xABU });
        QVERIFY(state.assignImportedBuffers(
            cs,
            tc,
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 1U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            { },
            { dormant_screen }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.clearUndoStack();

        ClipboardPayload map_payload { };
        map_payload.type = State::CopyRange::MAP;
        map_payload.offset = 0;
        map_payload.blockSize = 2;
        map_payload.skip = 0;
        map_payload.count = 1;
        map_payload.sourceRowWidth = 2;
        map_payload.mapCells = { uint16_t { 7U }, uint16_t { 8U } };

        state.paste(0, map_payload);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 7);
        QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), 0xAB);
        QCOMPARE(state.getScreenColorFromMap(QPoint(1, 0)), 0xAB);
    }

    // P2-9: swapChars, charInsertAt, charDeleteAt reject out-of-range indices in ECM
    // before effectiveCharIndex() wraps them via & 0x3F.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.clearUndoStack();
        QVERIFY(!state.swapChars(-1, 2));
        QVERIFY(!state.swapChars(2, 256));
        QVERIFY(!state.swapChars(2, 66)); // Same physical ECM char (2 == 66 & 0x3F).
        state.charInsertAt(-1);
        state.charInsertAt(256);
        state.charDeleteAt(-5);
        state.charDeleteAt(300);
        QCOMPARE(state.getUndoStack()->count(), 0);
    }

    // P2-10: PaintMapCellsCommand::mergeWith rejects merges with different command text
    // or _restoreScreenColors flags.
    {
        State state(QString(), QSize(8, 8));
        state.clearUndoStack();
        const std::vector<State::MapCellEdit> edit_a {
            State::MapCellEdit { QPoint(0, 0), uint16_t { 3U }, false, State::TILE_COLORS_DEFAULT, false, State::kDefaultScreenColor }
        };
        const std::vector<State::MapCellEdit> edit_b {
            State::MapCellEdit { QPoint(1, 0), uint16_t { 4U }, false, State::TILE_COLORS_DEFAULT, false, State::kDefaultScreenColor }
        };
        state.mapPaintCells(edit_a, true, QStringLiteral("Stamp"));
        state.mapPaintCells(edit_b, true, QStringLiteral("Stamp"));
        QCOMPARE(state.getUndoStack()->count(), 1);

        const std::vector<State::MapCellEdit> edit_c {
            State::MapCellEdit { QPoint(2, 0), uint16_t { 5U }, false, State::TILE_COLORS_DEFAULT, false, State::kDefaultScreenColor }
        };
        state.mapPaintCells(edit_c, true, QStringLiteral("Terrain"));
        QCOMPARE(state.getUndoStack()->count(), 2);

        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
        const std::vector<State::MapCellEdit> edit_d {
            State::MapCellEdit { QPoint(3, 0), uint16_t { 6U }, false, State::TILE_COLORS_DEFAULT, false, State::kDefaultScreenColor }
        };
        state.mapPaintCells(edit_d, true, QStringLiteral("Terrain"));
        QCOMPARE(state.getUndoStack()->count(), 3);
    }

    // P2-12: CropMapCommand on heterogeneous maps snapshots only the active map and
    // restores via _restoreSingleMap() even when the crop makes all maps equal-sized.
    {
        State state(QString(), QSize(40, 25));
        state.mapAdd();
        state.setActiveMapSize(QSize(20, 10));
        state.mapPaint(QPoint(3, 4), 42, false);
        state.colorMapPaint(QPoint(3, 4), 9);

        state.setMapIndex(0);
        state.mapPaint(QPoint(5, 6), 17, false);
        state.clearUndoStack();

        state.mapCrop(QRect(0, 0, 20, 10));
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapSize(0), QSize(20, 10));
        QCOMPARE(state.getMapSize(1), QSize(20, 10));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(5, 6)), 17);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 4)), 42);
        QCOMPARE(state.getColorFromMap(1, QPoint(3, 4)), 9);

        state.undo();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapSize(0), QSize(40, 25));
        QCOMPARE(state.getMapSize(1), QSize(20, 10));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(5, 6)), 17);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 4)), 42);
        QCOMPARE(state.getColorFromMap(1, QPoint(3, 4)), 9);

        state.redo();
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapSize(0), QSize(20, 10));
        QCOMPARE(state.getMapSize(1), QSize(20, 10));
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 4)), 42);
        QCOMPARE(state.getColorFromMap(1, QPoint(3, 4)), 9);
    }

    // Wave 4 prep: per-point tilePaintPixels() merges consecutive strokes across a
    // PER_CHAR_DEF Multicolor/Hi-Res seam into one undo command without macros.
    {
        State state;
        state.resetCharsetBuffer();
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setCharColorDirect(0, 10U); // >= 8 -> Multicolor sub-char
        state.setCharColorDirect(1, 2U); // < 8 -> Hi-Res sub-char
        state.clearUndoStack();

        const State::CharsetBuffer original = state.charset();
        state.tilePaintPixels(
            0,
            std::vector<State::TilePixelPenEdit> {
                { QPoint(0, 0), State::PEN_MULTICOLOR1 },
                { QPoint(8, 0), State::PEN_FOREGROUND },
            },
            false);
        state.tilePaintPixels(
            0,
            std::vector<State::TilePixelPenEdit> {
                { QPoint(2, 0), State::PEN_MULTICOLOR2 },
                { QPoint(9, 0), State::PEN_FOREGROUND },
            },
            true);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charset()[0U], uint8_t { 0x60U });
        QCOMPARE(state.charset()[8U], uint8_t { 0xC0U });

        // Non-mergeable follow-up starts a new undo command.
        state.tilePaintPixels(
            0,
            std::vector<State::TilePixelPenEdit> {
                { QPoint(10, 0), State::PEN_FOREGROUND },
            },
            false);
        QCOMPARE(state.getUndoStack()->count(), 2);
        QCOMPARE(state.charset()[8U], uint8_t { 0xE0U });

        state.undo();
        QCOMPARE(state.charset()[0U], uint8_t { 0x60U });
        QCOMPARE(state.charset()[8U], uint8_t { 0xC0U });

        state.undo();
        QCOMPARE(state.charset(), original);

        state.redo();
        QCOMPARE(state.charset()[0U], uint8_t { 0x60U });
        QCOMPARE(state.charset()[8U], uint8_t { 0xC0U });

        state.redo();
        QCOMPARE(state.charset()[8U], uint8_t { 0xE0U });
    }
}

QTEST_GUILESS_MAIN(TestStateAndCommands)
#include "tst_state_and_commands.moc"
