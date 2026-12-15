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
 * @file tst_state_and_commands.cpp
 * @brief Headless `QTest` suite verifying `State`, `QUndoCommand` subclasses, and `vchar64_core` services.
 *
 * Covers Hi-Res and Multicolor pixel painting/merging, interleaved vs contiguous
 * multi-char tile transforms (clear, flip, shift, rotate, invert), cross-width
 * clipboard paste clipping, `1024x1024` iterative flood-fill stack safety and
 * bounded undo patches, Colodore palette masking and runtime `QT_TR_NOOP`
 * translation, `TileAtlasCache` dirty-bitset invalidation, `DocumentImageRenderer`
 * selective PNG composition, `ClipboardCodec` adversarial wire validation,
 * `ActiveDocumentRelay` signal isolation, and `FileUtils` path-prefix checks.
 */

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTranslator>
#include <QtTest>

#include "commands.h"
#include "core/charsetimagecache.h"
#include "core/clipboardcodec.h"
#include "core/documentimagerenderer.h"
#include "core/gridselection.h"
#include "core/indexformat.h"
#include "core/tileatlascache.h"
#include "fileutils.h"
#include "palette.h"
#include "state.h"
#include "ui/activedocumentrelay.h"
#include "utils.h"

namespace {

/**
 * @brief In-memory QTranslator fixture verifying runtime `QT_TR_NOOP` lookup in `Palette::colorName`.
 */
class StubSpanishTranslator final : public QTranslator {
public:
    [[nodiscard]] bool isEmpty() const override
    {
        return false;
    }

    [[nodiscard]] QString translate(
        const char* context,
        const char* sourceText,
        const char* disambiguation,
        int n) const override
    {
        Q_UNUSED(disambiguation);
        Q_UNUSED(n);
        if (context != nullptr && sourceText != nullptr
            && std::strcmp(context, "Palette") == 0
            && std::strcmp(sourceText, "Black") == 0) {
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
    const auto originalCharset = state.charset();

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
    QCOMPARE(state.charset(), originalCharset);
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

    const auto originalCharset = state.charset();
    QVERIFY(state.shouldBeDisplayedInMulticolor2(1));

    // Paint top-left char of 2x2 tile 1 (char index 4), row 0, double-width pixel pairs x = 0, 2, 4, 6:
    // BG (00), FG (11), MC1 (01), MC2 (10) => 0b00'11'01'10 (0x36).
    state.tilePaint(1, QPoint(0, 0), State::PEN_BACKGROUND, false);
    state.tilePaint(1, QPoint(2, 0), State::PEN_FOREGROUND, false);
    state.tilePaint(1, QPoint(4, 0), State::PEN_MULTICOLOR1, false);
    state.tilePaint(1, QPoint(6, 0), State::PEN_MULTICOLOR2, false);
    // Also paint bottom-right quadrant of 2x2 tile 1 (x=10 -> right char col 1, y=10 -> bottom char row 2).
    state.tilePaint(1, QPoint(10, 10), State::PEN_FOREGROUND, false);

    const size_t topLeftCharBase = static_cast<size_t>(state.getCharIndexFromTileIndex(1)) * 8U;
    QCOMPARE(state.charset()[topLeftCharBase], static_cast<uint8_t>(0x36U));
    QCOMPARE(state.tileGetPen(1, QPoint(0, 0)), static_cast<int>(State::PEN_BACKGROUND));
    QCOMPARE(state.tileGetPen(1, QPoint(2, 0)), static_cast<int>(State::PEN_FOREGROUND));
    QCOMPARE(state.tileGetPen(1, QPoint(4, 0)), static_cast<int>(State::PEN_MULTICOLOR1));
    QCOMPARE(state.tileGetPen(1, QPoint(6, 0)), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(state.tileGetPen(1, QPoint(10, 10)), static_cast<int>(State::PEN_FOREGROUND));

    const auto paintedCharset = state.charset();
    while (state.getUndoStack()->canUndo()) {
        state.undo();
    }
    QCOMPARE(state.charset(), originalCharset);

    while (state.getUndoStack()->canRedo()) {
        state.redo();
    }
    QCOMPARE(state.charset(), paintedCharset);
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
        for (int c = 0; c < 256; ++c) {
            const bool owned = (c >= 8 && c <= 11);
            for (size_t row = 0; row < 8U; ++row) {
                const size_t idx = static_cast<size_t>(c) * 8U + row;
                QCOMPARE(state.charset()[idx], owned ? static_cast<uint8_t>(0U) : seeded[idx]);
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
        for (int c = 0; c < 256; ++c) {
            const bool owned = (c == 2 || c == 66 || c == 130 || c == 194);
            for (size_t row = 0; row < 8U; ++row) {
                const size_t idx = static_cast<size_t>(c) * 8U + row;
                QCOMPARE(state.charset()[idx], owned ? static_cast<uint8_t>(0U) : seeded[idx]);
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

    State::TileColorsBuffer initialColors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < initialColors.size(); ++i) {
        initialColors[i] = static_cast<uint8_t>((i % 15U) + 1U); // Strictly 1..15 (never 0 / Black!)
    }
    initialColors[5] = 6U; // < 8 -> Hi-Res on active tile 5
    state.setTileColorsDirect(initialColors.data(), initialColors.size());
    state.setTileIndex(5);
    state.clearUndoStack();

    const auto initialCharset = state.charset();
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(5));

    State::CharsetBuffer srcCharset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0xAAU });
    State::TileColorsBuffer srcColors = initialColors;
    srcColors[0] = 14U; // >= 8 -> Multicolor when pasted onto tile 5!

    ClipboardPayload payload { };
    payload.offset = 0;
    payload.blockSize = 1;
    payload.skip = 0;
    payload.count = 1;
    payload.type = State::CopyRange::TILES;
    payload.tileProperties = { QSize(1, 1), 1 };
    payload.charset = srcCharset;
    payload.tileColors = srcColors;

    QSignalSpy spyCharset(&state, &State::charsetUpdated);
    QSignalSpy spyColor(&state, &State::colorPropertiesUpdated);
    QSignalSpy spyMc(&state, &State::multicolorModeToggled);
    QSignalSpy spyContents(&state, &State::contentsChanged);

    state.paste(5, payload);
    QCOMPARE(state.tileColors()[5], static_cast<uint8_t>(14U));
    QVERIFY(state.shouldBeDisplayedInMulticolor2(5));
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), true);

    spyCharset.clear();
    spyColor.clear();
    spyContents.clear();

    // Undo MUST restore all 256 tile colors bit-identically (fixing Defect C3 black wipeout!).
    state.undo();
    QCOMPARE(state.charset(), initialCharset);
    QCOMPARE(state.tileColors(), initialColors);
    for (const uint8_t c : state.tileColors()) {
        QVERIFY(c != 0U);
    }
    QVERIFY(spyCharset.count() >= 1);
    QVERIFY(spyColor.count() >= 1);
    QCOMPARE(spyColor.first().at(0).toInt(), static_cast<int>(State::PEN_FOREGROUND));
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), false);
    QVERIFY(spyContents.count() >= 1);

    // 10x undo/redo cycles preserve exact sizes and values without std::back_inserter growth.
    for (int cycle = 0; cycle < 10; ++cycle) {
        state.redo();
        QCOMPARE(state.tileColors()[5], static_cast<uint8_t>(14U));
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::TILE_COLORS_BUFFER_SIZE));
        state.undo();
        QCOMPARE(state.tileColors(), initialColors);
        QCOMPARE(state.charset(), initialCharset);
    }
}

void TestStateAndCommands::testPasteCommandCrossWidthMapStrideAndClipping()
{
    // Source 10x10 map: 3x2 block at (1, 1) has cells {11,12,13} and {21,22,23}.
    State::MapBuffer srcMap(100U, uint16_t { 0U });
    for (size_t i = 0; i < srcMap.size(); ++i) {
        srcMap[i] = static_cast<uint16_t>(i);
    }

    ClipboardPayload range { };
    range.offset = 11; // (1, 1) in width 10
    range.blockSize = 3;
    range.skip = 7; // 10 - 3
    range.count = 2;
    range.type = State::CopyRange::MAP;
    range.mapCells = srcMap;

    State dst;
    State::MapBuffer initialDstMap(40U * 25U, 0xFEU);
    QVERIFY(dst.replaceMap(QSize(40, 25), initialDstMap));
    dst.clearUndoStack();

    // Paste at (5, 4) -> offset 4 * 40 + 5 = 165. Must use destination stride 40 (NOT source 10!).
    dst.paste(4 * 40 + 5, range);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(5, 4)), 11);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(6, 4)), 12);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(7, 4)), 13);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(5, 5)), 21);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(6, 5)), 22);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(7, 5)), 23);
    // Verify cell at offset (165 + 10 = 175 -> (15, 4)) was NOT touched!
    QCOMPARE(dst.getTileIndexFromMap(QPoint(15, 4)), 0xFE);

    dst.undo();
    QCOMPARE(dst.map(), initialDstMap);

    // Paste at bottom-right corner (39, 24) -> offset 24 * 40 + 39 = 999: clips cleanly to 1x1 cell {11}.
    dst.paste(24 * 40 + 39, range);
    QCOMPARE(dst.map().size(), static_cast<size_t>(40U * 25U));
    QCOMPARE(dst.getTileIndexFromMap(QPoint(39, 24)), 11);
    QCOMPARE(dst.getTileIndexFromMap(QPoint(38, 24)), 0xFE);

    dst.undo();
    QCOMPARE(dst.map(), initialDstMap);
}

void TestStateAndCommands::testCutCommandCharsTilesAndMapUndoRedo()
{
    State state;
    State::CharsetBuffer seededCharset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seededCharset.size(); ++i) {
        seededCharset[i] = static_cast<uint8_t>((i % 251U) + 1U);
    }
    State::TileColorsBuffer seededColors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < seededColors.size(); ++i) {
        seededColors[i] = static_cast<uint8_t>((i % 15U) + 1U); // No 0s!
    }
    State::MapBuffer seededMap(16U * 16U, 0U);
    for (size_t i = 0; i < seededMap.size(); ++i) {
        seededMap[i] = static_cast<uint16_t>((i % 200U) + 5U);
    }

    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.assignImportedBuffers(seededCharset, seededColors, QSize(16, 16), seededMap));
    state.clearUndoStack();

    // 1. Cut CHARS (chars 2..3)
    State::CopyRange charCut { };
    charCut.offset = 2;
    charCut.blockSize = 2;
    charCut.skip = 0;
    charCut.count = 1;
    charCut.type = State::CopyRange::CHARS;
    charCut.tileProperties = state.tileProperties();
    state.cut(charCut);
    for (size_t b = 16U; b < 32U; ++b) {
        QCOMPARE(state.charset()[b], static_cast<uint8_t>(0U));
    }
    state.undo();
    QCOMPARE(state.charset(), seededCharset);
    QCOMPARE(state.tileColors(), seededColors);

    // 2. Cut TILES (2x2 tile index 3 -> chars 12..15)
    State::CopyRange tileCut { };
    tileCut.offset = 3;
    tileCut.blockSize = 1;
    tileCut.skip = 0;
    tileCut.count = 1;
    tileCut.type = State::CopyRange::TILES;
    tileCut.tileProperties = state.tileProperties();
    state.cut(tileCut);
    for (size_t b = 12U * 8U; b < 16U * 8U; ++b) {
        QCOMPARE(state.charset()[b], static_cast<uint8_t>(0U));
    }
    const auto afterTileCutCharset = state.charset();
    state.undo();
    QCOMPARE(state.charset(), seededCharset);
    QCOMPARE(state.tileColors(), seededColors);
    state.redo();
    QCOMPARE(state.charset(), afterTileCutCharset);
    state.undo();

    // 3. Cut MAP (4x3 rectangle starting at (3, 2))
    State::CopyRange mapCut { };
    mapCut.offset = 2 * 16 + 3;
    mapCut.blockSize = 4;
    mapCut.skip = 16 - 4;
    mapCut.count = 3;
    mapCut.type = State::CopyRange::MAP;
    state.cut(mapCut);
    for (int y = 2; y < 5; ++y) {
        for (int x = 3; x < 7; ++x) {
            QCOMPARE(state.getTileIndexFromMap(QPoint(x, y)), 0);
        }
    }
    const auto afterMapCut = state.map();
    state.undo();
    QCOMPARE(state.map(), seededMap);
    state.redo();
    QCOMPARE(state.map(), afterMapCut);
}

void TestStateAndCommands::testFlipTileHorizontallyHiResVsMulticolor()
{
    constexpr uint8_t kSeed = 0x1BU; // 0b00'01'10'11 -> 1-bit rev: 0xD8 (11011000); 2-bit rev: 0xE4 (11 10 01 00)

    // (A) Hi-Res (_multicolorMode = false, pen = 10)
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer buf = state.charset();
        buf[0] = kSeed;
        state.setCharsetBytes(buf.data(), buf.size());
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
        State::CharsetBuffer buf = state.charset();
        buf[0] = kSeed;
        state.setCharsetBytes(buf.data(), buf.size());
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
        State::CharsetBuffer buf = state.charset();
        buf[0] = kSeed;
        state.setCharsetBytes(buf.data(), buf.size());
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
        std::fill(buf.begin(), buf.end(), uint8_t { 0U });
        buf[0] = kSeed; // top-left char row 0
        buf[8] = 0x30U; // top-right char row 0 (0b00'11'00'00 -> 2-bit rev 0b00'00'11'00 = 0x0C)
        state.setCharsetBytes(buf.data(), buf.size());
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
    State::CharsetBuffer buf = State::makeDefaultCharsetBuffer();
    // 2x3 tile 0 spans 6 chars: (x=0,y=0)->0, (x=1,y=0)->1, (x=0,y=1)->2, (x=1,y=1)->3, (x=0,y=2)->4, (x=1,y=2)->5
    for (int yChar = 0; yChar < 3; ++yChar) {
        for (int row = 0; row < 8; ++row) {
            const int scanline = yChar * 8 + row; // 0..23
            buf[static_cast<size_t>((yChar * 2 + 0) * 8 + row)] = static_cast<uint8_t>(scanline + 1);
            buf[static_cast<size_t>((yChar * 2 + 1) * 8 + row)] = static_cast<uint8_t>(101 + scanline);
        }
    }
    state.setCharsetBytes(buf.data(), buf.size());
    state.clearUndoStack();

    state.tileFlipVertically(0);
    for (int yChar = 0; yChar < 3; ++yChar) {
        for (int row = 0; row < 8; ++row) {
            const int scanline = yChar * 8 + row;
            const int expectedSrc = 23 - scanline;
            QCOMPARE(
                state.charset()[static_cast<size_t>((yChar * 2 + 0) * 8 + row)],
                static_cast<uint8_t>(expectedSrc + 1));
            QCOMPARE(
                state.charset()[static_cast<size_t>((yChar * 2 + 1) * 8 + row)],
                static_cast<uint8_t>(101 + expectedSrc));
        }
    }

    state.undo();
    QCOMPARE(state.charset(), buf);
}

void TestStateAndCommands::testShiftTileLeftAndRightHiResAndMulticolor()
{
    // (A) Hi-Res 2x1 tile: row 0 = [0x80, 0x01]
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1 }));
        state.setMulticolorModeDirect(false);
        State::CharsetBuffer buf = State::makeDefaultCharsetBuffer();
        buf[0] = 0x80U;
        buf[8] = 0x01U;
        state.setCharsetBytes(buf.data(), buf.size());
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
        QCOMPARE(state.charset(), buf);
    }

    // (B) Multicolor 2x1 tile (pen >= 8): row 0 = [0xC0, 0x1B] (11 00 00 00 | 00 01 10 11)
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 1), 1 }));
        state.setMulticolorModeDirect(true);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 12U);
        State::CharsetBuffer buf = State::makeDefaultCharsetBuffer();
        buf[0] = 0xC0U;
        buf[8] = 0x1BU;
        state.setCharsetBytes(buf.data(), buf.size());
        state.clearUndoStack();

        // ShiftLeft wraps 2-bit pixel pair: [00 00 00 00 | 01 10 11 11] => [0x00, 0x6F]
        state.tileShiftLeft(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x00U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x6FU));

        state.undo();
        QCOMPARE(state.charset(), buf);

        // ShiftRight wraps rightmost 2-bit pair (11) into leftmost bits of char 0: [11 11 00 00 | 00 00 01 10] => [0xF0, 0x06]
        state.tileShiftRight(0);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0xF0U));
        QCOMPARE(state.charset()[8], static_cast<uint8_t>(0x06U));

        state.undo();
        QCOMPARE(state.charset(), buf);
    }
}

void TestStateAndCommands::testShiftTileUpAndDownMultiChar()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer buf = State::makeDefaultCharsetBuffer();
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int yChar = scanline / 8;
        const int row = scanline % 8;
        buf[static_cast<size_t>((yChar * 2 + 0) * 8 + row)] = static_cast<uint8_t>(0x10 + scanline);
        buf[static_cast<size_t>((yChar * 2 + 1) * 8 + row)] = static_cast<uint8_t>(0x20 + scanline);
    }
    state.setCharsetBytes(buf.data(), buf.size());
    state.clearUndoStack();

    state.tileShiftUp(0);
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int yChar = scanline / 8;
        const int row = scanline % 8;
        const int srcScan = (scanline + 1) % 16;
        QCOMPARE(
            state.charset()[static_cast<size_t>((yChar * 2 + 0) * 8 + row)],
            static_cast<uint8_t>(0x10 + srcScan));
        QCOMPARE(
            state.charset()[static_cast<size_t>((yChar * 2 + 1) * 8 + row)],
            static_cast<uint8_t>(0x20 + srcScan));
    }

    state.undo();
    QCOMPARE(state.charset(), buf);

    state.tileShiftDown(0);
    for (int scanline = 0; scanline < 16; ++scanline) {
        const int yChar = scanline / 8;
        const int row = scanline % 8;
        const int srcScan = (scanline + 15) % 16;
        QCOMPARE(
            state.charset()[static_cast<size_t>((yChar * 2 + 0) * 8 + row)],
            static_cast<uint8_t>(0x10 + srcScan));
        QCOMPARE(
            state.charset()[static_cast<size_t>((yChar * 2 + 1) * 8 + row)],
            static_cast<uint8_t>(0x20 + srcScan));
    }

    state.undo();
    QCOMPARE(state.charset(), buf);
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
    const auto beforeRotate = state.charset();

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
    QCOMPARE(state.charset(), beforeRotate);

    // 4x clockwise rotations yield the exact original pattern.
    state.redo();
    state.tileRotate(0);
    state.tileRotate(0);
    state.tileRotate(0);
    QCOMPARE(state.charset(), beforeRotate);
}

void TestStateAndCommands::testRotateTileDisabledOnNonSquareAndMulticolorNoOp()
{
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seeded.size(); ++i) {
        seeded[i] = static_cast<uint8_t>((i * 37U + 13U) & 0xFFU);
    }

    auto assertNoOpRotate = [&](State& st, int tileIdx) {
        const auto expected = st.charset();
        QSignalSpy spyTile(&st, &State::tileUpdated);
        QSignalSpy spyContents(&st, &State::contentsChanged);

        QVERIFY(!st.canRotateTile(tileIdx));
        st.tileRotate(tileIdx);

        QCOMPARE(st.charset(), expected);
        QCOMPARE(st.getUndoStack()->count(), 0);
        QVERIFY(st.getUndoStack()->isClean());
        QVERIFY(!st.isModified());
        QCOMPARE(spyTile.count(), 0);
        QCOMPARE(spyContents.count(), 0);
    };

    // (1) Non-square Hi-Res tiles: 2x1, 1x2, 2x3
    for (const QSize nonSquare : { QSize(2, 1), QSize(1, 2), QSize(2, 3) }) {
        State state;
        state.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(state.setTilePropertiesDirect({ nonSquare, 1 }));
        state.setMulticolorModeDirect(false);
        state.clearUndoStack();
        assertNoOpRotate(state, 0);
    }

    // (2) Square 1x1 & 2x2 Multicolor tiles (effective pen 8..15) in GLOBAL and PER_TILE modes
    for (const QSize sq : { QSize(1, 1), QSize(2, 2) }) {
        State stateGlobal;
        stateGlobal.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(stateGlobal.setTilePropertiesDirect({ sq, 1 }));
        stateGlobal.setMulticolorModeDirect(true);
        stateGlobal.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        stateGlobal.setPenColorDirect(State::PEN_FOREGROUND, 8U);
        stateGlobal.clearUndoStack();
        assertNoOpRotate(stateGlobal, 0);

        State statePerTile;
        statePerTile.setCharsetBytes(seeded.data(), seeded.size());
        QVERIFY(statePerTile.setTilePropertiesDirect({ sq, 1 }));
        statePerTile.setMulticolorModeDirect(true);
        statePerTile.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        statePerTile.setPenColorDirect(State::PEN_FOREGROUND, 2U); // Global < 8, per-tile >= 8
        statePerTile.setTileColorDirect(0, 15U);
        statePerTile.clearUndoStack();
        assertNoOpRotate(statePerTile, 0);
    }
}

void TestStateAndCommands::testInvertTileCommand()
{
    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
    const std::array<uint8_t, 4> kPattern = { 0x00U, 0xFFU, 0xAAU, 0x55U };
    for (size_t i = 0; i < 32U; ++i) {
        seeded[i] = kPattern[i % kPattern.size()];
    }
    state.setCharsetBytes(seeded.data(), seeded.size());
    state.clearUndoStack();

    QSignalSpy spyTile(&state, &State::tileUpdated);
    state.tileInvert(0);
    QCOMPARE(spyTile.count(), 1);
    for (size_t i = 0; i < 32U; ++i) {
        QCOMPARE(state.charset()[i], static_cast<uint8_t>(~seeded[i]));
    }

    state.undo();
    QCOMPARE(state.charset(), seeded);
}

void TestStateAndCommands::testPaintMapCommandMergeAndBoundedPatch()
{
    State state;
    State::MapBuffer zeroMap(128U * 128U, 0x00U);
    QVERIFY(state.replaceMap(QSize(128, 128), zeroMap));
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
    QCOMPARE(state.map(), zeroMap);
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
    const qint64 elapsedMs = timer.elapsed();
    // Under Debug + ASan/UBSan allow generous headroom, while guaranteeing iterative completion.
    QVERIFY2(elapsedMs < 5000, qPrintable(QStringLiteral("Flood fill took %1 ms").arg(elapsedMs)));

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
    State::MapBuffer initialMap(100U, 0x01U);
    for (int y = 4; y <= 6; ++y) {
        for (int x = 4; x <= 6; ++x) {
            initialMap[static_cast<size_t>(y * 10 + x)] = 0x09U;
        }
    }
    initialMap[static_cast<size_t>(5 * 10 + 5)] = 0x01U;

    State state;
    QVERIFY(state.replaceMap(QSize(10, 10), initialMap));
    state.clearUndoStack();

    // Flood-fill exterior (0, 0) with 0x09 (same value as the pre-existing obstacle ring!).
    state.mapFill(QPoint(0, 0), 0x09);

    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(9, 9)), 0x09);
    // Enclosed pocket at (5, 5) must NOT be reached by 4-way flood fill.
    QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 0x01);

    // Undo MUST preserve the pre-existing 0x09 obstacle ring at (4..6, 4..6) (except (5,5) == 0x01)!
    state.undo();
    QCOMPARE(state.map(), initialMap);
    QCOMPARE(state.getTileIndexFromMap(QPoint(4, 4)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(6, 6)), 0x09);
    QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 0x01);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x01);
}

void TestStateAndCommands::testFloodFillNegativeOobAndSameTileNoOp()
{
    State state;
    const State::MapBuffer initialMap(64U, 0x03U);
    QVERIFY(state.replaceMap(QSize(8, 8), initialMap));
    state.clearUndoStack();

    const std::array<QPoint, 5> oobCoords = {
        QPoint(-1, 0),
        QPoint(0, -1),
        QPoint(8, 0),
        QPoint(0, 8),
        QPoint(INT_MIN, INT_MAX),
    };

    for (const QPoint pt : oobCoords) {
        const auto plan = state.collectFloodFillRegion(pt, 0x03U, 0x05U);
        QVERIFY(plan.coords.empty());
        state.mapFill(pt, 0x05);
    }

    // Same-tile replacement (target == replacement == 0x03) is a clean no-op.
    const auto samePlan = state.collectFloodFillRegion(QPoint(2, 2), 0x03U, 0x03U);
    QVERIFY(samePlan.coords.empty());
    state.mapFill(QPoint(2, 2), 0x03);

    QCOMPARE(state.getUndoStack()->count(), 0);
    QCOMPARE(state.map(), initialMap);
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
    const State::MapBuffer expectedCropped = { 1U, 2U, 5U, 6U };
    QCOMPARE(state.map(), expectedCropped);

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

    QSignalSpy spyProps(&state, &State::tilePropertiesUpdated);
    state.setTileProperties({ QSize(2, 2), 64 });

    QCOMPARE(spyProps.count(), 1);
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
    alignas(State::ExportProperties) std::array<uint8_t, sizeof(State::ExportProperties)> rawA { };
    alignas(State::ExportProperties) std::array<uint8_t, sizeof(State::ExportProperties)> rawB { };
    rawA.fill(0xAAU);
    rawB.fill(0x55U);

    auto* propsA = new (rawA.data()) State::ExportProperties();
    auto* propsB = new (rawB.data()) State::ExportProperties();

    propsA->addresses[0] = 0x2000U;
    propsA->addresses[1] = 0x2800U;
    propsA->addresses[2] = 0xD800U;
    propsA->addresses[3] = 0x4800U;
    propsA->format = State::EXPORT_FORMAT_ASM;
    propsA->features = State::EXPORT_FEATURE_ALL;
    propsA->mapWidth = State::MapExportWidth::kAuto;

    propsB->addresses[0] = 0x2000U;
    propsB->addresses[1] = 0x2800U;
    propsB->addresses[2] = 0xD800U;
    propsB->addresses[3] = 0x4800U;
    propsB->format = State::EXPORT_FORMAT_ASM;
    propsB->features = State::EXPORT_FEATURE_ALL;
    propsB->mapWidth = State::MapExportWidth::kAuto;

    QVERIFY(*propsA == *propsB);
    QVERIFY(!(*propsA != *propsB));

    State state;
    state.setExportPropertiesDirect(*propsA);
    state.clearUndoStack();

    // Identical ExportProperties is a no-op (zero undo command pushed).
    state.setExportProperties(*propsB);
    QCOMPARE(state.getUndoStack()->count(), 0);

    // Changing format, addresses[3], or mapWidth pushes SetExportPropertiesCommand and round-trips undo/redo.
    propsB->format = State::EXPORT_FORMAT_C;
    state.setExportProperties(*propsB);
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_C);

    state.undo();
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_ASM);
    state.redo();
    QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_C);

    propsB->addresses[3] = 0x5000U;
    state.setExportProperties(*propsB);
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(state.exportProperties().addresses[3], static_cast<uint16_t>(0x5000U));
    state.undo();
    QCOMPARE(state.exportProperties().addresses[3], static_cast<uint16_t>(0x4800U));

    propsB->addresses[3] = 0x4800U;
    propsB->mapWidth = State::MapExportWidth::k16Bit;
    state.setExportProperties(*propsB);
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

    QSignalSpy spyColor(&state, &State::colorPropertiesUpdated);
    QSignalSpy spyMc(&state, &State::multicolorModeToggled);
    QSignalSpy spyPen(&state, &State::selectedPenChanged);

    state.setSelectedPen(State::PEN_MULTICOLOR2);
    QCOMPARE(state.getSelectedPen(), static_cast<int>(State::PEN_MULTICOLOR2));
    QCOMPARE(spyPen.count(), 1);
    QCOMPARE(spyPen.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_MULTICOLOR2));

    // Masking & 0x0F across pens 0..3: 0x1F -> 0x0F (15 >= 8).
    state.setColorForPen(State::PEN_BACKGROUND, 0x16);
    QCOMPARE(state.getColorForPen(State::PEN_BACKGROUND), 6);
    QVERIFY(spyColor.count() >= 1);

    // Enable multicolor while GLOBAL FG is 3 (< 8): shouldBeDisplayedInMulticolor2(0) remains false.
    state.setMulticolorMode(true);
    QVERIFY(state.isMulticolorMode());
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    // Switch GLOBAL -> PER_TILE where tile 0 color is 12 (>= 8): crosses into multicolor display!
    spyMc.clear();
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), true);

    // Set tile 0 color from 12 -> 0x15 (& 0x0F == 5 < 8): crosses back to Hi-Res display!
    state.setColorForPen(State::PEN_FOREGROUND, 0x15, 0);
    QCOMPARE(state.getColorForPen(State::PEN_FOREGROUND, 0), 5);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), false);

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
    state.setMulticolorMode(true);
    state.setColorForPen(State::PEN_FOREGROUND, 12); // >= 8
    state.setTileColorDirect(0, 3U); // < 8 (PER_TILE would be Hi-Res)
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

    spyMc.clear();
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), true);

    state.undo();
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.redo();
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
}

void TestStateAndCommands::testPaletteColodoreOobMaskingAndRuntimeTr()
{
    const int savedPalette = Palette::activePalette();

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

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testTileAtlasCacheDirtyTrackingAndFullInvalidation()
{
    const int savedPalette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State stateA;
    stateA.resetCharsetBuffer();
    stateA.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    stateA.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White (#FFFFFF in Pepto)

    State stateB;
    stateB.resetCharsetBuffer();
    stateB.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    stateB.setPenColorDirect(State::PEN_FOREGROUND, 1U);
    State::CharsetBuffer bufB = stateB.charset();
    bufB[0] = 0xFFU; // Tile 0 top row all white in stateB
    stateB.setCharsetBytes(bufB.data(), bufB.size());

    TileAtlasCache cache;
    cache.sync(stateA);
    QCOMPARE(cache.atlasImage().format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(cache.lastSyncedTileCount(), 256);

    const QRect tile0Rect = cache.sourceRectForTile(0);
    const QRect tile5Rect = cache.sourceRectForTile(5);
    QCOMPARE(cache.atlasImage().pixelColor(tile0Rect.topLeft()), QColor(0x00, 0x00, 0x00));
    QCOMPARE(cache.atlasImage().pixelColor(tile5Rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (1) Paint tile 5 on stateA and mark ONLY tile 5 dirty -> incremental 1-tile sync.
    stateA.tilePaint(5, QPoint(0, 0), State::PEN_FOREGROUND, false);
    cache.markTileDirty(5);
    cache.sync(stateA);
    QCOMPARE(cache.lastSyncedTileCount(), 1);
    QCOMPARE(cache.atlasImage().pixelColor(tile5Rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(cache.atlasImage().pixelColor(tile0Rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (2) Switch bound State pointer to stateB WITHOUT calling markAllDirty() -> automatic full invalidation!
    cache.sync(stateB);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile0Rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(cache.atlasImage().pixelColor(tile5Rect.topLeft()), QColor(0x00, 0x00, 0x00));

    // (3) Switch global Palette::PEPTO -> Palette::COLODORE -> automatic full invalidation (#FFFFFF -> #FEFEFE)!
    Palette::setActivePalette(Palette::COLODORE);
    cache.sync(stateB);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile0Rect.topLeft()), QColor(0xFE, 0xFE, 0xFE));

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testCharsetImageCacheRebuildTriggersAndRendererParity()
{
    const int savedPalette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);

    State stateA;
    stateA.resetCharsetBuffer();
    stateA.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    stateA.setPenColorDirect(State::PEN_FOREGROUND, 1U); // White (#FFFFFF in Pepto)

    State stateB;
    stateB.resetCharsetBuffer();

    CharsetImageCache cache;

    // First sync rasterizes and matches the PNG-export renderer pixel-for-pixel.
    const QImage& first = cache.sync(stateA);
    QVERIFY(cache.lastSyncRebuilt());
    QCOMPARE(first.size(), QSize(256, 64));
    QCOMPARE(first.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(first,
        DocumentImageRenderer::renderCharset(stateA, false)
            .convertToFormat(QImage::Format_ARGB32_Premultiplied));

    // (1) Nothing changed -> cached image is reused.
    (void)cache.sync(stateA);
    QVERIFY(!cache.lastSyncRebuilt());

    // (2) Charset bytes change: the cache relies on explicit invalidate() from widget slots.
    State::CharsetBuffer buf = stateA.charset();
    buf[0] = 0xFFU; // Char 0, row 0: all foreground pixels.
    stateA.setCharsetBytes(buf.data(), buf.size());
    (void)cache.sync(stateA);
    QVERIFY(!cache.lastSyncRebuilt());
    cache.invalidate();
    QCOMPARE(cache.sync(stateA).pixelColor(0, 0), QColor(0xFF, 0xFF, 0xFF));
    QVERIFY(cache.lastSyncRebuilt());

    // (3) Active document switch -> automatic rebuild.
    (void)cache.sync(stateB);
    QVERIFY(cache.lastSyncRebuilt());
    (void)cache.sync(stateB);
    QVERIFY(!cache.lastSyncRebuilt());

    // (4) Global palette switch -> automatic rebuild.
    Palette::setActivePalette(Palette::COLODORE);
    (void)cache.sync(stateB);
    QVERIFY(cache.lastSyncRebuilt());

    Palette::setActivePalette(savedPalette);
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
    const int savedPalette = Palette::activePalette();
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
    const QImage charsetOpaque = DocumentImageRenderer::renderCharset(state, false);
    QCOMPARE(charsetOpaque.size(), QSize(256, 64));
    QCOMPARE(qAlpha(charsetOpaque.pixel(1, 0)), 255);
    QCOMPARE(QColor::fromRgba(charsetOpaque.pixel(1, 0)), Palette::getColor(6));

    const QImage tilesetTrans = DocumentImageRenderer::renderTileset(state, true);
    QCOMPARE(tilesetTrans.size(), QSize(256, 64)); // 16 cols * 16px, 4 rows * 16px

    const QImage mapTrans = DocumentImageRenderer::renderMap(state, true);
    QCOMPARE(mapTrans.size(), QSize(64, 48)); // 4 * 16 x 3 * 16
    QCOMPARE(qAlpha(mapTrans.pixel(0, 0)), 255);
    QCOMPARE(QColor::fromRgba(mapTrans.pixel(0, 0)), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(qAlpha(mapTrans.pixel(1, 0)), 0);

    // (B) Selective PNG export: tileset ONLY
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base, /*exportTileset=*/true, /*exportMap=*/false).isOk());
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("scene-map.png"))));
    }

    // (C) Selective PNG export: map ONLY
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base, /*exportTileset=*/false, /*exportMap=*/true).isOk());
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("scene-map.png"))));
    }

    // (D) Selective PNG export: BOTH tileset & map readable back via QImage::load()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(state.exportPNG(base, /*exportTileset=*/true, /*exportMap=*/true).isOk());

        QImage loadedTileset;
        QImage loadedMap;
        QVERIFY(loadedTileset.load(dir.filePath(QStringLiteral("scene-charset.png"))));
        QVERIFY(loadedMap.load(dir.filePath(QStringLiteral("scene-map.png"))));
        QCOMPARE(loadedTileset.size(), QSize(256, 64));
        QCOMPARE(loadedMap.size(), QSize(64, 48));
    }

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testClipboardCodecRoundTripAndAdversarialRejection()
{
    QCOMPARE(QString::fromLatin1(ClipboardCodec::kMimeType), QStringLiteral("application/x-vchar64-clip-v2"));

    State state;
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    State::CharsetBuffer seededCharset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < seededCharset.size(); ++i) {
        seededCharset[i] = static_cast<uint8_t>((i * 17U) & 0xFFU);
    }
    State::TileColorsBuffer seededColors = State::makeDefaultTileColorsBuffer();
    for (size_t i = 0; i < seededColors.size(); ++i) {
        seededColors[i] = static_cast<uint8_t>(i & 0x0FU);
    }
    State::MapBuffer seededMap(12U * 8U, 0U);
    for (size_t i = 0; i < seededMap.size(); ++i) {
        seededMap[i] = static_cast<uint16_t>(i + 1U);
    }
    QVERIFY(state.assignImportedBuffers(seededCharset, seededColors, QSize(12, 8), seededMap));

    // Round-trip MAP selection with sourceRowWidth
    State::CopyRange mapSel { };
    mapSel.type = State::CopyRange::MAP;
    mapSel.offset = 1 * 12 + 2;
    mapSel.blockSize = 4;
    mapSel.skip = 12 - 4;
    mapSel.count = 3;
    mapSel.tileProperties = { QSize(-1, -1), -1 };

    const ClipboardPayload extracted = ClipboardCodec::fromStateSelection(state, mapSel);
    const QByteArray encoded = ClipboardCodec::serialize(extracted);
    const auto decodedRes = ClipboardCodec::deserialize(encoded);
    QVERIFY(decodedRes.isOk());
    QCOMPARE(decodedRes.value().type, State::CopyRange::MAP);
    QCOMPARE(decodedRes.value().blockSize, 4);
    QCOMPARE(decodedRes.value().count, 3);
    QCOMPARE(decodedRes.value().sourceRowWidth, 4);
    QCOMPARE(decodedRes.value().mapCells.size(), static_cast<size_t>(12));

    const State::CopyRange roundTrippedRange = decodedRes.value().toCopyRange();
    QCOMPARE(roundTrippedRange.sourceRowWidth, 4);

    // Reject empty, bad-magic, and truncated payloads safely.
    QVERIFY(!ClipboardCodec::deserialize(QByteArray { }).isOk());
    QVERIFY(!ClipboardCodec::deserialize(QByteArray("VC64NOPE0123456789012345678901234567890123456789012345")).isOk());
    QVERIFY(!ClipboardCodec::deserialize(encoded.left(encoded.size() - 1)).isOk());
}

void TestStateAndCommands::testActiveDocumentRelayIsolationAndLifecycle()
{
    auto docA = std::make_unique<State>();
    auto docB = std::make_unique<State>();
    docA->resetCharsetBuffer();
    docB->resetCharsetBuffer();
    docA->clearUndoStack();
    docB->clearUndoStack();

    ActiveDocumentRelay relay;
    QCOMPARE(relay.activeState(), nullptr);

    std::vector<State*> observedTransitions;
    connect(&relay, &ActiveDocumentRelay::activeStateChanged, &relay, [&observedTransitions](State* st) {
        observedTransitions.push_back(st);
    });

    QSignalSpy spyTileUpdated(&relay, &ActiveDocumentRelay::tileUpdated);
    QSignalSpy spyBytesUpdated(&relay, &ActiveDocumentRelay::bytesUpdated);
    QSignalSpy spyColorUpdated(&relay, &ActiveDocumentRelay::colorPropertiesUpdated);
    QSignalSpy spyMulticolor(&relay, &ActiveDocumentRelay::multicolorModeToggled);
    QSignalSpy spyContents(&relay, &ActiveDocumentRelay::contentsChanged);
    QSignalSpy spyTileIndex(&relay, &ActiveDocumentRelay::tileIndexUpdated);
    QSignalSpy spyMapIndex(&relay, &ActiveDocumentRelay::mapIndexUpdated);
    QSignalSpy spyCanUndo(&relay, &ActiveDocumentRelay::canUndoChanged);
    QSignalSpy spyUndoIndex(&relay, &ActiveDocumentRelay::undoIndexChanged);
    QSignalSpy spyUndoClean(&relay, &ActiveDocumentRelay::undoCleanChanged);
    QSignalSpy spyUndoText(&relay, &ActiveDocumentRelay::undoTextChanged);
    QSignalSpy spyRedoText(&relay, &ActiveDocumentRelay::redoTextChanged);

    auto clearAllSpies = [&]() {
        spyTileUpdated.clear();
        spyBytesUpdated.clear();
        spyColorUpdated.clear();
        spyMulticolor.clear();
        spyContents.clear();
        spyTileIndex.clear();
        spyMapIndex.clear();
        spyCanUndo.clear();
        spyUndoIndex.clear();
        spyUndoClean.clear();
        spyUndoText.clear();
        spyRedoText.clear();
    };

    // 1. Bind docA (and verify idempotent re-bind does not re-emit activeStateChanged).
    relay.setActiveState(docA.get());
    relay.setActiveState(docA.get());
    QCOMPARE(relay.activeState(), docA.get());
    QCOMPARE(observedTransitions.size(), static_cast<size_t>(1));
    QCOMPARE(observedTransitions[0], docA.get());

    // Mutate active docA -> signals forward through relay.
    State::CopyRange charCut { };
    charCut.offset = 0;
    charCut.blockSize = 1;
    charCut.skip = 0;
    charCut.count = 1;
    charCut.type = State::CopyRange::CHARS;
    charCut.tileProperties = docA->tileProperties();

    docA->tilePaint(2, QPoint(0, 0), State::PEN_FOREGROUND, false);
    docA->cut(charCut);
    docA->setColorForPen(State::PEN_BACKGROUND, 6);
    docA->setMulticolorMode(true);
    docA->setTileIndex(7);
    docA->mapAdd();
    docA->setMapIndex(0);
    QVERIFY(spyTileUpdated.count() >= 1);
    QVERIFY(spyBytesUpdated.count() >= 1);
    QVERIFY(spyColorUpdated.count() >= 1);
    QCOMPARE(spyMulticolor.count(), 1);
    QVERIFY(spyContents.count() >= 1);
    QCOMPARE(spyTileIndex.count(), 1);
    QCOMPARE(spyTileIndex.first().at(0).toInt(), 7);
    QCOMPARE(spyMapIndex.count(), 2);
    QCOMPARE(spyMapIndex.at(0).at(0).toInt(), 1);
    QCOMPARE(spyMapIndex.at(1).at(0).toInt(), 0);
    QVERIFY(spyCanUndo.count() >= 1);
    QCOMPARE(spyCanUndo.last().at(0).toBool(), true);
    QVERIFY(spyUndoIndex.count() >= 4);
    QVERIFY(spyUndoClean.count() >= 1);
    QCOMPARE(spyUndoClean.last().at(0).toBool(), false);
    QVERIFY(spyUndoText.count() >= 1);
    QCOMPARE(spyUndoText.last().at(0).toString(), QStringLiteral("Add Map"));
    docA->undo();
    QVERIFY(spyRedoText.count() >= 1);
    QCOMPARE(spyRedoText.last().at(0).toString(), QStringLiteral("Add Map"));

    // 2. Mutate inactive docB while docA is active -> ZERO relay signals may fire!
    clearAllSpies();
    docB->tilePaint(4, QPoint(1, 1), State::PEN_FOREGROUND, false);
    docB->cut(charCut);
    docB->setColorForPen(State::PEN_FOREGROUND, 14);
    docB->setMulticolorMode(true);
    docB->setTileIndex(12);
    docB->mapAdd();
    docB->setMapIndex(0);
    docB->undo();
    QCOMPARE(spyTileUpdated.count(), 0);
    QCOMPARE(spyBytesUpdated.count(), 0);
    QCOMPARE(spyColorUpdated.count(), 0);
    QCOMPARE(spyMulticolor.count(), 0);
    QCOMPARE(spyContents.count(), 0);
    QCOMPARE(spyTileIndex.count(), 0);
    QCOMPARE(spyMapIndex.count(), 0);
    QCOMPARE(spyCanUndo.count(), 0);
    QCOMPARE(spyUndoIndex.count(), 0);
    QCOMPARE(spyUndoClean.count(), 0);
    QCOMPARE(spyUndoText.count(), 0);
    QCOMPARE(spyRedoText.count(), 0);

    // 3. Switch active state to docB -> docA becomes completely isolated; docB forwards cleanly.
    relay.setActiveState(docB.get());
    QCOMPARE(relay.activeState(), docB.get());
    QCOMPARE(observedTransitions.size(), static_cast<size_t>(2));
    QCOMPARE(observedTransitions[1], docB.get());
    clearAllSpies();

    docA->tilePaint(3, QPoint(0, 0), State::PEN_FOREGROUND, false);
    docA->setMapIndex(1);
    docA->undo();
    QCOMPARE(spyTileUpdated.count(), 0);
    QCOMPARE(spyContents.count(), 0);
    QCOMPARE(spyMapIndex.count(), 0);
    QCOMPARE(spyUndoIndex.count(), 0);

    docB->tileInvert(4);
    QVERIFY(docB->replaceMaps(docB->mapSize(), { docB->map(), docB->map() }));
    docB->setMapIndex(1);
    QCOMPARE(spyTileUpdated.count(), 1);
    QCOMPARE(spyTileUpdated.first().at(0).toInt(), 4);
    QCOMPARE(spyMapIndex.count(), 1);
    QCOMPARE(spyMapIndex.first().at(0).toInt(), 1);
    QVERIFY(spyContents.count() >= 1);
    QCOMPARE(spyUndoIndex.count(), 1);

    // 4. Destroy currently active docB directly -> QObject::destroyed handler must detach & emit nullptr!
    State* rawDocB = docB.get();
    Q_UNUSED(rawDocB);
    docB.reset();
    QCOMPARE(relay.activeState(), nullptr);
    QCOMPARE(observedTransitions.size(), static_cast<size_t>(3));
    QCOMPARE(observedTransitions[2], nullptr);
}

void TestStateAndCommands::testFileUtilsPathBoundaryAndReplaceExtension()
{
    QVERIFY(FileUtils::getShortNativePath(QString()).isEmpty());
    QVERIFY(FileUtils::replaceExtension(QString(), QStringLiteral("bin")).isEmpty());

#ifdef Q_OS_UNIX
    const QString homePath = QDir::cleanPath(QDir::homePath());
    if (!homePath.isEmpty() && homePath != QStringLiteral("/")) {
        QCOMPARE(FileUtils::getShortNativePath(homePath), QStringLiteral("~"));
        QCOMPARE(
            FileUtils::getShortNativePath(homePath + QStringLiteral("/progs/c64/demo.vchar64proj")),
            QStringLiteral("~/progs/c64/demo.vchar64proj"));

        // Sibling home prefix (e.g. /Users/alice vs /Users/alice_smith) MUST NOT match '~'!
        const QString siblingPrefixPath = homePath + QStringLiteral("_smith/demo.vchar64proj");
        const QString shortenedSibling = FileUtils::getShortNativePath(siblingPrefixPath);
        QVERIFY2(
            !shortenedSibling.startsWith(QLatin1Char('~')),
            qPrintable(QStringLiteral("Unexpected '~' shortening on sibling prefix: %1").arg(shortenedSibling)));
        QCOMPARE(shortenedSibling, QDir::toNativeSeparators(QDir::cleanPath(siblingPrefixPath)));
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
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const auto touch = [&dir](const QString& name) {
        const QString path = dir.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            return QString();
        }
        file.write("x", 1);
        return QFileInfo(path).absoluteFilePath();
    };

    const QString koala = touch(QStringLiteral("picture.koa"));
    const QString ctm = touch(QStringLiteral("level.ctm"));
    const QString vsf = touch(QStringLiteral("snapshot.vsf"));
    const QString prgUpper = touch(QStringLiteral("FONT.PRG"));
    const QString klaUpper = touch(QStringLiteral("TITLE.KLA"));
    const QString project = touch(QStringLiteral("hero.v2.vchar64proj"));
    const QString png = touch(QStringLiteral("sprite.png"));
    const QString bmp = touch(QStringLiteral("tile.bmp"));
    const QString jpg = touch(QStringLiteral("photo.jpg"));
    const QString jpegUpper = touch(QStringLiteral("COVER.JPEG"));
    const QString gif = touch(QStringLiteral("anim.gif"));
    const QString webp = touch(QStringLiteral("icon.webp"));
    const QString ttf = touch(QStringLiteral("demo.ttf"));
    const QString otfUpper = touch(QStringLiteral("UPPER.OTF"));
    const QString text = touch(QStringLiteral("notes.txt"));
    const QString noSuffix = touch(QStringLiteral("README"));
    for (const QString& p :
        { koala, ctm, vsf, prgUpper, klaUpper, project, png, bmp, jpg, jpegUpper, gif, webp, ttf, otfUpper, text,
            noSuffix }) {
        QVERIFY(!p.isEmpty());
    }
    QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("folder.bin")));

    const QList<QUrl> urls = {
        QUrl::fromLocalFile(koala), // import, dropped first
        QUrl::fromLocalFile(png), // image import, interleaved
        QUrl::fromLocalFile(ctm),
        QUrl(QStringLiteral("https://example.com/remote.prg")), // not local
        QUrl::fromLocalFile(vsf),
        QUrl::fromLocalFile(bmp),
        QUrl::fromLocalFile(text), // unsupported: would load as raw bytes
        QUrl::fromLocalFile(prgUpper), // uppercase suffix
        QUrl::fromLocalFile(jpg),
        QUrl::fromLocalFile(dir.filePath(QStringLiteral("missing.bin"))), // does not exist
        QUrl::fromLocalFile(dir.filePath(QStringLiteral("folder.bin"))), // directory
        QUrl::fromLocalFile(klaUpper), // uppercase Koala suffix
        QUrl::fromLocalFile(jpegUpper), // uppercase JPEG suffix
        QUrl::fromLocalFile(png), // duplicate image
        QUrl::fromLocalFile(noSuffix), // no suffix
        QUrl::fromLocalFile(ctm), // duplicate
        QUrl::fromLocalFile(gif),
        QUrl::fromLocalFile(project), // multi-dot stem
        QUrl::fromLocalFile(webp),
        QUrl::fromLocalFile(ttf), // TrueType font import
        QUrl::fromLocalFile(otfUpper), // uppercase OpenType font suffix
        QUrl::fromLocalFile(ttf), // duplicate font
    };

    // Render as "action|path" strings so a failure prints a readable diff.
    const auto describe = [](const QList<FileUtils::DroppedFile>& files) {
        QStringList out;
        for (const FileUtils::DroppedFile& f : files) {
            const char* action = "";
            switch (f.action) {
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
            out.append(QStringLiteral("%1|%2").arg(QLatin1String(action), f.path));
        }
        return out;
    };

    // Opens first (drop order), then imports (drop order).
    const QStringList expected = {
        QStringLiteral("open|") + ctm,
        QStringLiteral("open|") + prgUpper,
        QStringLiteral("open|") + project,
        QStringLiteral("koala|") + koala,
        QStringLiteral("image|") + png,
        QStringLiteral("vice|") + vsf,
        QStringLiteral("image|") + bmp,
        QStringLiteral("image|") + jpg,
        QStringLiteral("koala|") + klaUpper,
        QStringLiteral("image|") + jpegUpper,
        QStringLiteral("image|") + gif,
        QStringLiteral("image|") + webp,
        QStringLiteral("font|") + ttf,
        QStringLiteral("font|") + otfUpper,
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

    const std::array<int, State::PEN_MAX> expectedDefaults = { 1, 5, 7, 11, 6 };
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        QCOMPARE(Palette::getColorForPen(nullptr, pen), Palette::getColor(expectedDefaults[static_cast<size_t>(pen)]));
    }

    QSignalSpy spyColor(&state, &State::colorPropertiesUpdated);
    state.setColorForPen(State::PEN_BACKGROUND3, 0x1A);
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 10);
    QCOMPARE(spyColor.count(), 1);
    QCOMPARE(spyColor.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_BACKGROUND3));
    QVERIFY(state.isModified());

    state.undo();
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
    state.redo();
    QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 10);

    const int undoCountBeforeNoOp = state.getUndoStack()->count();
    spyColor.clear();
    state.setColorForPen(State::PEN_BACKGROUND3, 10);
    QCOMPARE(spyColor.count(), 0);
    QCOMPARE(state.getUndoStack()->count(), undoCountBeforeNoOp);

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
    QSignalSpy spyCharMode(&state, &State::characterModeChanged);
    QSignalSpy spyMc(&state, &State::multicolorModeToggled);

    // HIRES -> EXTENDED_COLOR: emits characterModeChanged once, 0 multicolorModeToggled.
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.isExtendedColorMode());
    QVERIFY(!state.isMulticolorMode());
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyCharMode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyMc.count(), 0);

    // Setting already-active mode must be a complete no-op.
    const int countAfterEnterEcm = state.getUndoStack()->count();
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyCharMode.count(), 0);
    QCOMPARE(spyMc.count(), 0);
    QCOMPARE(state.getUndoStack()->count(), countAfterEnterEcm);

    // EXTENDED_COLOR -> HIRES: emits characterModeChanged once, 0 multicolorModeToggled.
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyCharMode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(spyMc.count(), 0);

    // HIRES -> EXTENDED_COLOR -> MULTICOLOR: crossing into MC emits multicolorModeToggled(true).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    spyCharMode.clear();
    spyMc.clear();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyCharMode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), true);

    // MULTICOLOR -> EXTENDED_COLOR: leaving MC emits multicolorModeToggled(false).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyCharMode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), false);

    // SetMulticolorModeCommand undo from ECM must revert to EXTENDED_COLOR (not Hi-Res).
    state.clearUndoStack();
    spyCharMode.clear();
    spyMc.clear();
    state.setMulticolorMode(true);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), true);
    spyCharMode.clear();

    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(spyCharMode.takeFirst().at(0).value<State::CharacterMode>(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyMc.count(), 1);
    QCOMPARE(spyMc.takeFirst().at(0).toBool(), false);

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
    const State::CharGlyph oobGlyph = state.getCharFromTile(1, 1, 0);
    QCOMPARE(oobGlyph, (State::CharGlyph { }));
    const State::CharGlyph zeroed { };
    state.setCharForTile(1, 1, 0, zeroed);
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
    for (size_t g = 0U; g < 8U; ++g) {
        for (size_t row = 0U; row < 8U; ++row) {
            seed[g * 8U + row] = static_cast<uint8_t>(0x10U + g * 8U + row);
        }
    }
    for (size_t row = 0; row < 8; ++row) {
        seed[63U * 8U + row] = static_cast<uint8_t>(0xA0U + row);
    }
    for (int c = 64; c <= 71; ++c) {
        for (size_t row = 0; row < 8; ++row) {
            seed[static_cast<size_t>(c) * 8U + row] = static_cast<uint8_t>(0x5AU ^ static_cast<uint8_t>(c));
        }
    }
    state.setCharsetBytes(seed.data(), seed.size());
    state.clearUndoStack();

    state.tileClear(7);
    for (int g = 0; g < 8; ++g) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(g) * 8U + row], uint8_t { 0U });
        }
    }
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[63U * 8U + row], uint8_t { 0U });
    }
    // Raw bytes at chars 64..71 must remain untouched.
    for (int c = 64; c <= 71; ++c) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(c) * 8U + row], seed[static_cast<size_t>(c) * 8U + row]);
        }
    }

    state.undo();
    QCOMPARE(state.charset(), seed);

    // 2. Non-self-aliased interleaved 2x2 tile straddling bank boundary:
    //    tile 62 with interleaved = 2 -> logical {62, 64, 66, 68} -> physical {62, 0, 2, 4}.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 2 }));
    QVERIFY(!state.hasAliasedSubChars(62));
    QVERIFY(state.canRotateTile(62));
    const std::array<int, 4> tile62Phys = { 62, 0, 2, 4 };
    for (size_t idx = 0; idx < tile62Phys.size(); ++idx) {
        const size_t base = static_cast<size_t>(tile62Phys[idx]) * 8U;
        for (size_t row = 0; row < 8; ++row) {
            seed[base + row] = static_cast<uint8_t>((idx + 1U) * 17U + row);
        }
    }
    state.setCharsetBytes(seed.data(), seed.size());
    state.clearUndoStack();

    // Rotate 90 deg clockwise + undo.
    state.tileRotate(62);
    QVERIFY(state.charset() != seed);
    for (int c = 64; c <= 71; ++c) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(c) * 8U + row], seed[static_cast<size_t>(c) * 8U + row]);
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
    for (int c = 64; c <= 71; ++c) {
        for (size_t row = 0; row < 8; ++row) {
            QCOMPARE(state.charset()[static_cast<size_t>(c) * 8U + row], seed[static_cast<size_t>(c) * 8U + row]);
        }
    }

    // 3. _pasteChars across 63 -> 64 and logical Color RAM preservation.
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::CharsetBuffer pasteCharsSrc = State::makeDefaultCharsetBuffer();
    State::TileColorsBuffer pasteColorsSrc(static_cast<size_t>(State::kMaxArbitraryTiles), uint8_t { 1U });
    for (size_t c = 0U; c < 4U; ++c) {
        std::fill_n(pasteCharsSrc.data() + c * 8U, 8U, static_cast<uint8_t>(0x30U + c));
        pasteColorsSrc[c] = static_cast<uint8_t>(10U + c);
    }

    state.setTileColorDirect(0, 5U);
    state.setTileColorDirect(1, 6U);
    state.setTileColorDirect(62, 1U);
    state.setTileColorDirect(63, 2U);
    state.setTileColorDirect(64, 3U);
    state.setTileColorDirect(65, 4U);
    state.clearUndoStack();

    ClipboardPayload charPayload { };
    charPayload.offset = 0;
    charPayload.blockSize = 4;
    charPayload.skip = 0;
    charPayload.count = 1;
    charPayload.sourceRowWidth = 16;
    charPayload.type = State::CopyRange::CHARS;
    charPayload.tileProperties = state.tileProperties();
    charPayload.charset = pasteCharsSrc;
    charPayload.tileColors = pasteColorsSrc;

    QSignalSpy spyBytes(&state, &State::bytesUpdated);
    state.paste(62, charPayload);

    // Physical glyphs 62, 63, 0, 1 receive copied bytes.
    QCOMPARE(state.charset()[62 * 8], uint8_t { 0x30U });
    QCOMPARE(state.charset()[63 * 8], uint8_t { 0x31U });
    QCOMPARE(state.charset()[0 * 8], uint8_t { 0x32U });
    QCOMPARE(state.charset()[1 * 8], uint8_t { 0x33U });
    // Raw 64..65 remain untouched.
    QCOMPARE(state.charset()[64 * 8], seed[64 * 8]);
    QCOMPARE(state.charset()[65 * 8], seed[65 * 8]);
    // All bytesUpdated positions must be < 512.
    QCOMPARE(spyBytes.count(), 4);
    const std::array<int, 4> expectedBytePos = { 62 * 8, 63 * 8, 0 * 8, 1 * 8 };
    for (int i = 0; i < 4; ++i) {
        QCOMPARE(spyBytes.at(i).at(0).toInt(), expectedBytePos[static_cast<size_t>(i)]);
        QCOMPARE(spyBytes.at(i).at(1).toInt(), 8);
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
    State::CharsetBuffer tilePasteSrc = State::makeDefaultCharsetBuffer();
    for (size_t g = 0U; g < 9U; ++g) {
        std::fill_n(tilePasteSrc.data() + g * 8U, 8U, static_cast<uint8_t>(0xC0U + g));
    }
    State::TileColorsBuffer tilePasteColors = State::makeDefaultTileColorsBuffer();
    tilePasteColors[0] = 9U;
    state.setTileColorDirect(7, 2U);
    ClipboardPayload tilePayload { };
    tilePayload.offset = 0;
    tilePayload.blockSize = 1;
    tilePayload.skip = 0;
    tilePayload.count = 1;
    tilePayload.sourceRowWidth = 1;
    tilePayload.type = State::CopyRange::TILES;
    tilePayload.tileProperties = state.tileProperties();
    tilePayload.charset = tilePasteSrc;
    tilePayload.tileColors = tilePasteColors;

    spyBytes.clear();
    state.paste(7, tilePayload);
    QCOMPARE(state.charset()[63 * 8], uint8_t { 0xC0U });
    for (size_t g = 0U; g < 8U; ++g) {
        QCOMPARE(state.charset()[g * 8U], static_cast<uint8_t>(0xC1U + g));
    }
    for (int c = 64; c <= 71; ++c) {
        QCOMPARE(state.charset()[static_cast<size_t>(c) * 8U], seed[static_cast<size_t>(c) * 8U]);
    }
    for (const QList<QVariant>& emission : spyBytes) {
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
    for (int t = 0; t < state.maxTiles(); ++t) {
        QVERIFY(!state.hasAliasedSubChars(t));
    }

    // 2x2 with interleaved = 32 -> {0, 32, 64, 96} -> {0, 32, 0, 32} (self-aliased).
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 32 }));
    QVERIFY(state.hasAliasedSubChars(0));
    QVERIFY(!state.canRotateTile(0));

    // 2x2 with interleaved = 64 -> {0, 64, 128, 192} -> {0, 0, 0, 0} (4x self-aliased).
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 64 }));
    QVERIFY(state.hasAliasedSubChars(0));
    QVERIFY(!state.canRotateTile(0));

    const State::CharGlyph initialGlyph { 0xAAU, 0x55U, 0x0FU, 0xF0U, 0x01U, 0x80U, 0x00U, 0xFFU };
    State::CharsetBuffer buf = State::makeDefaultCharsetBuffer();
    std::copy_n(initialGlyph.data(), 8U, buf.data());
    state.setCharsetBytes(buf.data(), buf.size());
    state.clearUndoStack();

    const int initialUndoCount = state.getUndoStack()->count();
    state.tileRotate(0);
    state.tileFlipHorizontally(0);
    state.tileFlipVertically(0);
    state.tileShiftLeft(0);
    state.tileShiftRight(0);
    state.tileShiftUp(0);
    state.tileShiftDown(0);
    QCOMPARE(state.getUndoStack()->count(), initialUndoCount);
    QCOMPARE(state.charset(), buf);

    // _tileInvert must invert physical glyph 0 exactly ONCE (not 4 times!).
    state.tileInvert(0);
    const State::CharGlyph expectedInverted { 0x55U, 0xAAU, 0xF0U, 0x0FU, 0xFEU, 0x7FU, 0xFFU, 0x00U };
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], expectedInverted[row]);
    }

    state.undo();
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], initialGlyph[row]);
    }

    state.redo();
    for (size_t row = 0; row < 8; ++row) {
        QCOMPARE(state.charset()[row], expectedInverted[row]);
    }
}

void TestStateAndCommands::testTileAtlasCacheEcmCrossBankDirtyAndContextInvalidation()
{
    const int savedPalette = Palette::activePalette();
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

    const std::array<std::pair<int, int>, 4> kBankTiles = { {
        { 1, 0 },
        { 65, 2 },
        { 129, 5 },
        { 193, 6 },
    } };
    for (const auto& [tileIdx, expectedBgPen] : kBankTiles) {
        const QRect rect = cache.sourceRectForTile(tileIdx);
        QCOMPARE(cache.atlasImage().pixelColor(rect.topLeft()), QColor(0xFF, 0xFF, 0xFF));
        QCOMPARE(
            cache.atlasImage().pixelColor(rect.topLeft() + QPoint(1, 0)),
            Palette::getColor(expectedBgPen));
    }

    const QRect tile2Rect = cache.sourceRectForTile(2);
    QCOMPARE(cache.atlasImage().pixelColor(tile2Rect.topLeft()), Palette::getColor(0));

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
    const QRect tile7Rect = cache.sourceRectForTile(7);
    // Sub-char 1 of tile 7 is char 64 (bank 1, physical glyph 0), located at pixel offset (+8, 0).
    QCOMPARE(cache.atlasImage().pixelColor(tile7Rect.topLeft() + QPoint(8, 0)), QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(
        cache.atlasImage().pixelColor(tile7Rect.topLeft() + QPoint(9, 0)),
        Palette::getColor(2));

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testDocumentImageRendererAndCharsetCacheEcm()
{
    const int savedPalette = Palette::activePalette();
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

    const QImage charsetOpaque = DocumentImageRenderer::renderCharset(state, false);
    QCOMPARE(charsetOpaque.format(), QImage::Format_ARGB32);

    CharsetImageCache charsetCache;
    const QImage& cachedCharset = charsetCache.sync(state);
    QVERIFY(charsetCache.lastSyncRebuilt());
    QCOMPARE(cachedCharset.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(cachedCharset, charsetOpaque.convertToFormat(QImage::Format_ARGB32_Premultiplied));

    struct BankCellSpec {
        int col;
        int row;
        int mapCellIndex;
        int fgColor;
        int bgColor;
        bool bg0Transparent;
    };
    const std::array<BankCellSpec, 4> kCells = { {
        { 1, 0, 0, 1, 6, true },
        { 1, 2, 1, 14, 2, false },
        { 1, 4, 2, 10, 5, false },
        { 1, 6, 3, 13, 7, false },
    } };

    for (const BankCellSpec& cell : kCells) {
        const int cx = cell.col * 8;
        const int cy = cell.row * 8;
        QCOMPARE(QColor::fromRgba(charsetOpaque.pixel(cx, cy)), Palette::getColor(cell.fgColor));
        QCOMPARE(QColor::fromRgba(charsetOpaque.pixel(cx + 1, cy)), Palette::getColor(cell.bgColor));
    }

    // Verify BG0-only transparency across renderCharset, renderTileset, and renderMap.
    const QImage charsetTrans = DocumentImageRenderer::renderCharset(state, true);
    const QImage tilesetTrans = DocumentImageRenderer::renderTileset(state, true);
    const QImage mapTrans = DocumentImageRenderer::renderMap(state, true);
    QCOMPARE(charsetTrans.format(), QImage::Format_ARGB32);
    QCOMPARE(tilesetTrans.format(), QImage::Format_ARGB32);
    QCOMPARE(mapTrans.format(), QImage::Format_ARGB32);

    for (const BankCellSpec& cell : kCells) {
        const int cx = cell.col * 8;
        const int cy = cell.row * 8;
        const int mx = cell.mapCellIndex * 8;

        for (const QImage* img : { &charsetTrans, &tilesetTrans }) {
            const QRgb fgPixel = img->pixel(cx, cy);
            const QRgb bgPixel = img->pixel(cx + 1, cy);
            QCOMPARE(qAlpha(fgPixel), 255);
            QCOMPARE(QColor::fromRgba(fgPixel), Palette::getColor(cell.fgColor));
            if (cell.bg0Transparent) {
                QCOMPARE(qAlpha(bgPixel), 0);
            } else {
                QCOMPARE(qAlpha(bgPixel), 255);
                QCOMPARE(QColor::fromRgba(bgPixel), Palette::getColor(cell.bgColor));
            }
        }

        const QRgb mapFgPixel = mapTrans.pixel(mx, 0);
        const QRgb mapBgPixel = mapTrans.pixel(mx + 1, 0);
        QCOMPARE(qAlpha(mapFgPixel), 255);
        QCOMPARE(QColor::fromRgba(mapFgPixel), Palette::getColor(cell.fgColor));
        if (cell.bg0Transparent) {
            QCOMPARE(qAlpha(mapBgPixel), 0);
        } else {
            QCOMPARE(qAlpha(mapBgPixel), 255);
            QCOMPARE(QColor::fromRgba(mapBgPixel), Palette::getColor(cell.bgColor));
        }
    }

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testActiveDocumentRelayCharacterModeChanged()
{
    auto docA = std::make_unique<State>();
    auto docB = std::make_unique<State>();

    ActiveDocumentRelay relay;
    QSignalSpy spyCharMode(&relay, &ActiveDocumentRelay::characterModeChanged);
    QVERIFY(spyCharMode.isValid());

    relay.setActiveState(docA.get());
    docA->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(
        spyCharMode.first().at(0).value<State::CharacterMode>(),
        State::CHARACTER_MODE_EXTENDED_COLOR);

    // Mutating inactive docB must emit 0 characterModeChanged signals through the relay.
    spyCharMode.clear();
    docB->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    docB->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(spyCharMode.count(), 0);

    // Switching active document forwards docB's transitions and isolates docA.
    relay.setActiveState(docB.get());
    docA->setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(spyCharMode.count(), 0);

    docB->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(spyCharMode.count(), 1);
    QCOMPARE(
        spyCharMode.first().at(0).value<State::CharacterMode>(),
        State::CHARACTER_MODE_EXTENDED_COLOR);
}

void TestStateAndCommands::testMultiMapNavigationInvariantsAndCopyReset()
{
    State state(QString(), QSize(4, 3));
    std::vector<State::MapBuffer> initialMaps = {
        State::MapBuffer(12U, 0x11U),
        State::MapBuffer(12U, 0x22U),
        State::MapBuffer(12U, 0x33U),
    };
    initialMaps[0][5] = 0x1AU;
    initialMaps[1][6] = 0x2BU;
    initialMaps[2][7] = 0x3CU;
    QVERIFY(state.replaceMaps(QSize(4, 3), initialMaps));
    state.clearUndoStack();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 0);

    QSignalSpy spyIdx(&state, &State::mapIndexUpdated);
    QSignalSpy spyContent(&state, &State::mapContentUpdated);
    QSignalSpy spyDirty(&state, &State::contentsChanged);

    // Switching tabs is view state only (no dirty flag / undo entry).
    state.setMapIndex(1);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(spyIdx.count(), 1);
    QCOMPARE(spyIdx.first().at(0).toInt(), 1);
    QCOMPARE(spyContent.count(), 1);
    QCOMPARE(spyDirty.count(), 0);
    QVERIFY(!state.isModified());
    QVERIFY(state.undoStack()->isClean());
    QCOMPARE(state.map(), state.mapAt(1));

    // Idempotent no-op emits zero signals.
    state.setMapIndex(1);
    QCOMPARE(spyIdx.count(), 1);
    QCOMPARE(spyContent.count(), 1);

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
    const std::vector<State::MapBuffer> twoMaps = {
        State::MapBuffer(16U, 0x41U),
        State::MapBuffer(16U, 0x42U),
    };
    QVERIFY(!state.replaceMaps(QSize(4, 4), std::vector<State::MapBuffer> { }));
    QCOMPARE(state.getMapCount(), 1);
    QVERIFY(!state.replaceMaps(QSize(4, 4), { State::MapBuffer(16U, 0x01U), State::MapBuffer(15U, 0x02U) }));
    QCOMPARE(state.getMapCount(), 1);
    QVERIFY(state.replaceMaps(QSize(4, 4), twoMaps));
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.maps(), twoMaps);
}

void TestStateAndCommands::testAddDuplicateAndDeleteMapCommandsUndoRedo()
{
    State state(QString(), QSize(4, 3));
    QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, 0x11U)));
    state.mapPaint(QPoint(1, 1), 0x22, false);
    state.clearUndoStack();

    QSignalSpy spyIdx(&state, &State::mapIndexUpdated);
    QSignalSpy spyContent(&state, &State::mapContentUpdated);
    QSignalSpy spyDirty(&state, &State::contentsChanged);

    // 1. mapAdd() appends zero-filled Map 1 and selects it.
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), State::MapBuffer(12U, 0x00U));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), static_cast<int>(0x11U));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), static_cast<int>(0x22U));
    QCOMPARE(spyIdx.count(), 1);
    QCOMPARE(spyIdx.first().at(0).toInt(), 1);
    QCOMPARE(spyContent.count(), 1);
    QCOMPARE(spyDirty.count(), 1);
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
    const State::MapBuffer deletedMiddleMap = state.mapAt(1);
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(0, 0)), static_cast<int>(0x33U));

    state.setMapIndex(2);
    const State::MapBuffer deletedLastMap = state.mapAt(2);
    state.mapDelete();
    QCOMPARE(state.getMapCount(), 2);
    QCOMPARE(state.getMapIndex(), 1);

    // Undo both deletions -> exact buffers restored at original indices and selected.
    state.undo();
    QCOMPARE(state.getMapCount(), 3);
    QCOMPARE(state.getMapIndex(), 2);
    QCOMPARE(state.mapAt(2), deletedLastMap);

    state.undo();
    QCOMPARE(state.getMapCount(), 4);
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), deletedMiddleMap);

    // Deleting when only 1 map remains is a complete no-op.
    State singleState;
    singleState.clearUndoStack();
    QSignalSpy spySingleIdx(&singleState, &State::mapIndexUpdated);
    QSignalSpy spySingleContent(&singleState, &State::mapContentUpdated);
    QSignalSpy spySingleDirty(&singleState, &State::contentsChanged);
    singleState.mapDelete();
    QCOMPARE(singleState.getMapCount(), 1);
    QCOMPARE(singleState.undoStack()->count(), 0);
    QCOMPARE(spySingleIdx.count(), 0);
    QCOMPARE(spySingleContent.count(), 0);
    QCOMPARE(spySingleDirty.count(), 0);
}

void TestStateAndCommands::testMultiMapCapacityLimits255And64MiB()
{
    // 1. kMaxMaps = 255 enforcement.
    {
        State state;
        std::vector<State::MapBuffer> maxMaps(
            static_cast<size_t>(State::kMaxMaps),
            State::MapBuffer(16U, 0x01U));
        QVERIFY(state.replaceMaps(QSize(4, 4), std::move(maxMaps)));
        state.clearUndoStack();

        QCOMPARE(state.getMapCount(), 255);
        QVERIFY(!state.canAddMap());
        state.mapAdd();
        state.mapDuplicate();
        QCOMPARE(state.getMapCount(), 255);
        QCOMPARE(state.undoStack()->count(), 0);

        // 256 maps rejected atomically without mutating existing state.
        std::vector<State::MapBuffer> tooManyMaps(256U, State::MapBuffer(16U, 0x02U));
        QVERIFY(!state.replaceMaps(QSize(4, 4), std::move(tooManyMaps)));
        QCOMPARE(state.getMapCount(), 255);
        QCOMPARE(state.mapAt(0)[0], static_cast<uint16_t>(0x01U));

        // 255 * 4096 * 4096 overflows INT32_MAX if computed in 32-bit int; must return false cleanly.
        QVERIFY(!state.canResizeMapsTo(QSize(4096, 4096)));
    }

    // 2. kMaxTotalMapCells = 64 MiB exact boundary with 4 x 4096 x 4096 maps.
    {
        State state;
        const size_t perMapCells = static_cast<size_t>(4096) * static_cast<size_t>(4096);
        std::vector<State::MapBuffer> fourHugeMaps(4U, State::MapBuffer(perMapCells, 0x00U));
        QVERIFY(state.replaceMaps(QSize(4096, 4096), std::move(fourHugeMaps)));
        state.clearUndoStack();

        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(4));
        QCOMPARE(state.colorMapAt(0).size(), perMapCells);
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
        std::vector<State::MapBuffer> threeMaps(3U, State::MapBuffer(4U, 0x03U));
        QVERIFY(state.replaceMaps(QSize(2, 2), std::move(threeMaps)));
        QVERIFY(state.canResizeMapsTo(QSize(4096, 4096)));
    }

    {
        State state;
        std::vector<State::MapBuffer> fiveMaps(5U, State::MapBuffer(4U, 0x05U));
        QVERIFY(state.replaceMaps(QSize(2, 2), std::move(fiveMaps)));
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
    const State::MapBuffer map0AfterFill = state.mapAt(0);

    state.setMapIndex(1);
    state.mapClear(0x30);
    const State::MapBuffer map1AfterClear = state.mapAt(1);

    ClipboardPayload mapPayload { };
    mapPayload.type = State::CopyRange::MAP;
    mapPayload.offset = 0;
    mapPayload.blockSize = 2;
    mapPayload.skip = 0;
    mapPayload.count = 2;
    mapPayload.sourceRowWidth = 2;
    mapPayload.mapCells = { 0x41U, 0x42U, 0x43U, 0x44U };
    state.paste(3 * 8 + 4, mapPayload); // paste at (4, 3) on Map 1
    const State::MapBuffer map1AfterPaste = state.mapAt(1);

    State::CharsetBuffer tmpCharset = state.charset();
    tmpCharset[0] = 0xAAU;
    ClipboardPayload charsPayload { };
    charsPayload.type = State::CopyRange::CHARS;
    charsPayload.offset = 0;
    charsPayload.blockSize = 1;
    charsPayload.skip = 0;
    charsPayload.count = 1;
    charsPayload.sourceRowWidth = 16;
    charsPayload.charset = tmpCharset;
    charsPayload.tileColors = state.tileColors();
    state.paste(5, charsPayload);

    QCOMPARE(state.undoStack()->count(), 6);

    // Switch to Map 0 and undo step by step.
    state.setMapIndex(0);

    // Undo PasteCommand(CHARS) -> MUST NOT switch _mapIndex away from 0.
    state.undo();
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0x00U));

    // Undo PasteCommand(MAP) -> MUST switch to Map 1 and restore map1AfterClear.
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1AfterClear);
    QCOMPARE(state.mapAt(0), map0AfterFill);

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
    QCOMPARE(state.mapAt(0), map0AfterFill);
    state.redo(); // ClearMapCommand (Map 1)
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1AfterClear);
    state.setMapIndex(0);
    state.redo(); // PasteCommand(MAP -> Map 1)
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1AfterPaste);
    state.setMapIndex(0);
    state.redo(); // PasteCommand(CHARS)
    QCOMPARE(state.getMapIndex(), 0);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xAAU));

    // 3. CutCommand (MAP vs CHARS) cross-map check.
    state.clearUndoStack();
    state.setMapIndex(1);
    State::CopyRange mapCutRange { };
    mapCutRange.type = State::CopyRange::MAP;
    mapCutRange.offset = 3 * 8 + 4;
    mapCutRange.blockSize = 2;
    mapCutRange.skip = 6;
    mapCutRange.count = 2;
    mapCutRange.sourceRowWidth = 8;
    state.cut(mapCutRange);

    state.setMapIndex(0);
    State::CopyRange charCutRange { };
    charCutRange.type = State::CopyRange::CHARS;
    charCutRange.offset = 5;
    charCutRange.blockSize = 1;
    charCutRange.skip = 0;
    charCutRange.count = 1;
    charCutRange.sourceRowWidth = 16;
    state.cut(charCutRange);

    // Undo CutCommand(CHARS) while viewing Map 1 -> stays on Map 1.
    state.setMapIndex(1);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.charset()[5U * 8U], static_cast<uint8_t>(0xAAU));

    // Undo CutCommand(MAP) while viewing Map 0 -> switches to Map 1 and restores Map 1.
    state.setMapIndex(0);
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1AfterPaste);
}

void TestStateAndCommands::testSetMapSizeCommandMultiMapUndoRedo()
{
    State state(QString(), QSize(4, 3));
    std::vector<State::MapBuffer> origMaps(3U, State::MapBuffer(12U, 0U));
    for (size_t m = 0; m < 3U; ++m) {
        for (size_t i = 0; i < 12U; ++i) {
            origMaps[m][i] = static_cast<uint8_t>((m + 1U) * 16U + i);
        }
    }
    QVERIFY(state.replaceMaps(QSize(4, 3), origMaps));
    state.setMapIndex(1);
    state.clearUndoStack();

    QSignalSpy spySize(&state, &State::mapSizeUpdated);
    QSignalSpy spyDirty(&state, &State::contentsChanged);

    // Grow 4x3 -> 6x5.
    state.setMapSize(QSize(6, 5));
    QCOMPARE(state.mapSize(), QSize(6, 5));
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(spySize.count(), 1);
    QCOMPARE(spyDirty.count(), 1);
    for (int m = 0; m < 3; ++m) {
        const State::MapBuffer& buf = state.mapAt(m);
        QCOMPARE(buf.size(), static_cast<size_t>(30));
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 6; ++x) {
                const uint16_t expected = (x < 4 && y < 3)
                    ? origMaps[static_cast<size_t>(m)][static_cast<size_t>(y * 4 + x)]
                    : uint16_t { 0x00U };
                QCOMPARE(buf[static_cast<size_t>(y * 6 + x)], expected);
            }
        }
    }
    const std::vector<State::MapBuffer> grownMaps = state.maps();

    // Shrink 6x5 -> 2x2.
    state.setMapSize(QSize(2, 2));
    QCOMPARE(state.mapSize(), QSize(2, 2));
    for (int m = 0; m < 3; ++m) {
        QCOMPARE(state.mapAt(m).size(), static_cast<size_t>(4));
    }
    const std::vector<State::MapBuffer> shrunkMaps = state.maps();

    // Undo shrink -> restores 6x5 bit-identically across all 3 maps.
    spySize.clear();
    spyDirty.clear();
    state.undo();
    QCOMPARE(state.mapSize(), QSize(6, 5));
    QCOMPARE(state.maps(), grownMaps);
    QCOMPARE(spySize.count(), 1);
    QCOMPARE(spyDirty.count(), 1);

    // Undo grow -> restores original 4x3 including cropped cells.
    spySize.clear();
    spyDirty.clear();
    state.undo();
    QCOMPARE(state.mapSize(), QSize(4, 3));
    QCOMPARE(state.maps(), origMaps);
    QCOMPARE(spySize.count(), 1);
    QCOMPARE(spyDirty.count(), 1);

    // Redo twice -> back to cropped 2x2 across all 3 maps.
    state.redo();
    state.redo();
    QCOMPARE(state.mapSize(), QSize(2, 2));
    QCOMPARE(state.maps(), shrunkMaps);
}

void TestStateAndCommands::testDocumentImageRendererAndExportPngMultiMap()
{
    const int savedPalette = Palette::activePalette();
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

    const QImage img0 = DocumentImageRenderer::renderMap(state, 0, false);
    const QImage img1 = DocumentImageRenderer::renderMap(state, 1, false);
    const QImage img2 = DocumentImageRenderer::renderMap(state, 2, false);
    const QImage imgActive = DocumentImageRenderer::renderMap(state, false);

    QVERIFY(img0 != img1);
    QVERIFY(img1 != img2);
    QVERIFY(img0 != img2);
    QCOMPARE(imgActive, img1);

    // Out-of-range mapIndex clamps cleanly to [0, getMapCount() - 1] without crash/UB.
    const QImage imgOobHigh = DocumentImageRenderer::renderMap(state, 99, false);
    const QImage imgOobLow = DocumentImageRenderer::renderMap(state, -1, false);
    QCOMPARE(imgOobHigh.size(), QSize(16, 16));
    QCOMPARE(imgOobLow.size(), QSize(16, 16));
    QCOMPARE(imgOobHigh, img2);
    QCOMPARE(imgOobLow, img0);

    // exportAllMaps = true writes world-charset.png + world-map01..03.png (and NOT world-map.png).
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("world.png"));
        QVERIFY(state.exportPNG(base, /*exportTileset=*/true, /*exportMap=*/true, /*transparent=*/false, /*exportAllMaps=*/true).isOk());

        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("world-charset.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("world-map.png"))));
        for (int i = 0; i < 3; ++i) {
            const QString mapPath = dir.filePath(QStringLiteral("world-map0%1.png").arg(i + 1));
            QVERIFY(QFileInfo::exists(mapPath));
            QImage loaded;
            QVERIFY(loaded.load(mapPath));
            QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, i, false));
        }
    }

    // exportAllMaps = false writes ONLY single-map.png matching active map index 1.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("single.png"));
        QVERIFY(state.exportPNG(base, /*exportTileset=*/false, /*exportMap=*/true, /*transparent=*/true, /*exportAllMaps=*/false).isOk());

        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("single-map.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("single-map01.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("single-map02.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("single-map03.png"))));

        QImage loaded;
        QVERIFY(loaded.load(dir.filePath(QStringLiteral("single-map.png"))));
        QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, 1, true));
    }

    // Single-map State with exportAllMaps = true writes one-map.png (NOT one-map01.png).
    {
        State singleMapState;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString base = dir.filePath(QStringLiteral("one.png"));
        QVERIFY(singleMapState.exportPNG(base, /*exportTileset=*/false, /*exportMap=*/true, /*transparent=*/false, /*exportAllMaps=*/true).isOk());
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("one-map.png"))));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("one-map01.png"))));
    }

    Palette::setActivePalette(savedPalette);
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
    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer();
    QVERIFY(state.assignImportedBuffers(charset, tileColors, QSize(3, 2), tiles0));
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
    std::vector<State::MapBuffer> origMaps(3U, State::MapBuffer(12U, 0U));
    std::vector<State::ColorMapBuffer> origColorMaps(3U, State::ColorMapBuffer(12U, 0U));
    for (size_t m = 0U; m < 3U; ++m) {
        for (size_t i = 0U; i < 12U; ++i) {
            origMaps[m][i] = static_cast<uint16_t>((m * 20U + i + 1U) & 0xFFU);
            origColorMaps[m][i] = static_cast<uint8_t>((m * 5U + i) & 0x0FU);
        }
    }
    QVERIFY(state.replaceMaps(QSize(4, 3), origMaps, origColorMaps));
    state.setMapIndex(1);
    state.clearUndoStack();

    // Grow 4x3 -> 6x5: newly grown color cells MUST be TILE_COLORS_DEFAULT (11U), never 0U.
    state.setMapSize(QSize(6, 5));
    QCOMPARE(state.mapSize(), QSize(6, 5));
    for (int m = 0; m < 3; ++m) {
        const State::ColorMapBuffer& colorBuf = state.colorMapAt(m);
        QCOMPARE(colorBuf.size(), static_cast<size_t>(30));
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 6; ++x) {
                const uint8_t expectedColor = (x < 4 && y < 3)
                    ? origColorMaps[static_cast<size_t>(m)][static_cast<size_t>(y * 4 + x)]
                    : State::TILE_COLORS_DEFAULT;
                QCOMPARE(colorBuf[static_cast<size_t>(y * 6 + x)], expectedColor);
            }
        }
    }
    const std::vector<State::ColorMapBuffer> grownColorMaps = state.colorMaps();

    // Shrink 6x5 -> 2x2: crops color cells cleanly.
    state.setMapSize(QSize(2, 2));
    for (int m = 0; m < 3; ++m) {
        QCOMPARE(state.colorMapAt(m).size(), static_cast<size_t>(4));
    }
    const std::vector<State::ColorMapBuffer> shrunkColorMaps = state.colorMaps();

    // Undo twice restores grown 6x5 and original 4x3 cropped colors bit-identically.
    state.undo();
    QCOMPARE(state.colorMaps(), grownColorMaps);
    state.undo();
    QCOMPARE(state.colorMaps(), origColorMaps);

    // Redo twice returns to 2x2 cropped colors.
    state.redo();
    QCOMPARE(state.colorMaps(), grownColorMaps);
    state.redo();
    QCOMPARE(state.colorMaps(), shrunkColorMaps);
}

void TestStateAndCommands::testMapPaintFillAndClearDeterministicPenRedo()
{
    State state(QString(), QSize(6, 5));
    State::MapBuffer initTiles(30U, 0x01U);
    // Vertical wall of tile 0x09 at x == 3 separating left (0..2) from right (4..5).
    for (int y = 0; y < 5; ++y) {
        initTiles[static_cast<size_t>(y * 6 + 3)] = 0x09U;
    }
    const State::ColorMapBuffer initColors(30U, 2U);
    QVERIFY(state.replaceMap(QSize(6, 5), initTiles, initColors));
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
    const State::ColorMapBuffer colorsAfterFill = state.colorMap();

    // 3. ClearMapCommand(0x20): fills all tiles with 0x20 and all colors with 4U.
    state.mapClear(0x20);
    QCOMPARE(state.undoStack()->count(), 3);
    QCOMPARE(state.colorMap(), State::ColorMapBuffer(30U, 4U));

    // Deterministic Undo -> Change Pen (4U -> 13U) -> Redo: MUST replay 4U, never 13U!
    state.undo();
    QCOMPARE(state.colorMap(), colorsAfterFill);
    state.undo();
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 4);
    state.undo();
    QCOMPARE(state.colorMap(), initColors);

    state.setPenColorDirect(State::PEN_FOREGROUND, 13U);

    state.redo();
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(2, 1)), 4);
    state.redo();
    QCOMPARE(state.colorMap(), colorsAfterFill);
    state.redo();
    QCOMPARE(state.colorMap(), State::ColorMapBuffer(30U, 4U));

    // 4. Repeat in FOREGROUND_COLOR_GLOBAL: _colorMaps MUST remain untouched even if switched to PER_CHAR before redo().
    QVERIFY(state.replaceMap(QSize(6, 5), initTiles, initColors));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setPenColorDirect(State::PEN_FOREGROUND, 14U);
    state.clearUndoStack();

    state.mapPaint(QPoint(1, 1), 0x10, true);
    state.mapFill(QPoint(0, 0), 0x05);
    state.mapClear(0x20);
    QCOMPARE(state.colorMap(), initColors);

    state.undo();
    state.undo();
    state.undo();
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.redo();
    state.redo();
    state.redo();
    QCOMPARE(state.colorMap(), initColors);
}

void TestStateAndCommands::testPaintColorMapCommandRectangularAndCrossMapUndoRedo()
{
    State state(QString(), QSize(8, 6));
    const State::MapBuffer map0Tiles(48U, 0x01U);
    const State::MapBuffer map1Tiles(48U, 0x07U);
    const State::ColorMapBuffer map0Colors(48U, 3U);
    const State::ColorMapBuffer map1Colors(48U, 5U);
    QVERIFY(state.replaceMaps(QSize(8, 6), { map0Tiles, map1Tiles }, { map0Colors, map1Colors }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setMapIndex(1);
    state.clearUndoStack();

    QSignalSpy spyContent(&state, &State::mapContentUpdated);
    QSignalSpy spyChanged(&state, &State::contentsChanged);

    // Inverted QRect(6, 5, -4, -4) normalizes via QRect::normalized() to (2..5, 1..4) and masks 0x1E -> 14.
    state.colorMapPaint(QRect(6, 5, -4, -4), 0x1E);
    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(spyContent.count(), 1);
    QCOMPARE(spyChanged.count(), 1);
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
    spyContent.clear();
    spyChanged.clear();
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getColorFromMap(1, QPoint(0, 0)), 1);
    QCOMPARE(spyContent.count(), 1);
    QCOMPARE(spyChanged.count(), 1);
    state.undo();
    state.undo();
    state.undo();
    QCOMPARE(state.colorMapAt(1), map1Colors);
    QCOMPARE(state.colorMapAt(0), map0Colors);
    QCOMPARE(state.mapAt(1), map1Tiles);

    // Switch to Map 0, redo -> switches back to Map 1 and re-applies.
    state.setMapIndex(0);
    state.redo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.getColorFromMap(1, QPoint(2, 1)), 14);
    QCOMPARE(state.getColorFromMap(1, QPoint(5, 4)), 14);
    QCOMPARE(state.colorMapAt(0), map0Colors);
}

void TestStateAndCommands::testTileAtlasCachePerCharLayersAndGlobalFgIsolation()
{
    const int savedPalette = Palette::activePalette();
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
    for (int c = 0; c < 16; ++c) {
        QVERIFY(!cache.isColorLayerInitialized(c));
    }

    // Requesting layer 2 materializes ONLY layer 2 with exact Pepto Red foreground pixels.
    const QImage& layer2 = cache.atlasImageForColor(state, 2);
    QVERIFY(cache.isColorLayerInitialized(2));
    for (int c = 0; c < 16; ++c) {
        if (c != 2) {
            QVERIFY(!cache.isColorLayerInitialized(c));
        }
    }
    const QRect tile5Rect = cache.sourceRectForTile(5);
    QCOMPARE(layer2.pixelColor(tile5Rect.topLeft()), Palette::getColor(2));

    // OOB color args mask & 0x0F (-1 -> 15, 18 -> 2).
    const QImage& layer15 = cache.atlasImageForColor(state, -1);
    QVERIFY(cache.isColorLayerInitialized(15));
    QCOMPARE(layer15.pixelColor(tile5Rect.topLeft()), Palette::getColor(15));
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
    const QRect tile2Rect = cache.sourceRectForTile(2);
    QCOMPARE(layer10.pixelColor(tile2Rect.topLeft()), Palette::getColor(3)); // MC1 Cyan
    QCOMPARE(layer10.pixelColor(tile2Rect.topLeft() + QPoint(2, 0)), Palette::getColor(2)); // 10 & 7 == 2
    QCOMPARE(layer4.pixelColor(tile2Rect.topLeft()), Palette::getColor(0)); // < 8 -> Hi-Res bit-pair 01 => bit1=0 (x=0), bit0=1 (x=1)
    QCOMPARE(layer4.pixelColor(tile2Rect.topLeft() + QPoint(1, 0)), Palette::getColor(4));

    // Critical PEN_FOREGROUND isolation: changing PEN_FOREGROUND updates base atlasImage()
    // WITHOUT invalidating or re-rasterizing already-cached color layer 2!
    const QImage layer2Snapshot = cache.atlasImageForColor(state, 2);
    const qint64 layer2KeyBefore = layer2Snapshot.cacheKey();
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U); // Yellow
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 256);
    QCOMPARE(cache.atlasImage().pixelColor(tile5Rect.topLeft()), Palette::getColor(7));
    QCOMPARE(cache.atlasImageForColor(state, 2).cacheKey(), layer2KeyBefore);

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
    for (int c = 0; c < 16; ++c) {
        QVERIFY(!cache.isColorLayerInitialized(c));
    }

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testDocumentImageRendererPerCharHiResMulticolorAndEcm()
{
    const int savedPalette = Palette::activePalette();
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

        const QImage mapImg = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(mapImg.size(), QSize(32, 16));
        QCOMPARE(mapImg.pixelColor(0, 0), Palette::getColor(1));
        QCOMPARE(mapImg.pixelColor(15, 15), Palette::getColor(1));
        QCOMPARE(mapImg.pixelColor(16, 0), Palette::getColor(2));
        QCOMPARE(mapImg.pixelColor(31, 15), Palette::getColor(2));

        const QImage tilesetImg = DocumentImageRenderer::renderTileset(state, false);
        QCOMPARE(tilesetImg.pixelColor(16, 0), Palette::getColor(7));
        const QImage charsetImg = DocumentImageRenderer::renderCharset(state, false);
        QCOMPARE(charsetImg.pixelColor(4 * 8, 0), Palette::getColor(7));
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

        const QImage img = DocumentImageRenderer::renderMap(state, false);
        // Cell (0,0) Hi-Res 1bpp with color 5: bits 7,6,5,2 set -> fg=5, others bg=0.
        QCOMPARE(img.pixelColor(0, 0), Palette::getColor(5));
        QCOMPARE(img.pixelColor(3, 0), Palette::getColor(0));
        QCOMPARE(img.pixelColor(5, 0), Palette::getColor(5));
        // Cell (1,0) Multicolor 2bpp with color 13 (fg=5):
        QCOMPARE(img.pixelColor(8 + 0, 0), Palette::getColor(5)); // pair 11 -> fg (5)
        QCOMPARE(img.pixelColor(8 + 2, 0), Palette::getColor(4)); // pair 10 -> MC2 (4)
        QCOMPARE(img.pixelColor(8 + 4, 0), Palette::getColor(3)); // pair 01 -> MC1 (3)
        QCOMPARE(img.pixelColor(8 + 6, 0), Palette::getColor(0)); // pair 00 -> BG (0)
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

        const QImage map0Img = DocumentImageRenderer::renderMap(state, 0, false);
        QCOMPARE(map0Img.pixelColor(0, 0), Palette::getColor(7)); // char 65 FG = 7
        QCOMPARE(map0Img.pixelColor(1, 0), Palette::getColor(2)); // char 65 bank 1 BG = 2
        QCOMPARE(map0Img.pixelColor(8, 0), Palette::getColor(10)); // char 193 FG = 10
        QCOMPARE(map0Img.pixelColor(9, 0), Palette::getColor(4)); // char 193 bank 3 BG = 4

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(state.exportPNG(dir.filePath(QStringLiteral("world.png")), false, true, false, true).isOk());
        for (int i = 0; i < 2; ++i) {
            QImage loaded;
            QVERIFY(loaded.load(dir.filePath(QStringLiteral("world-map0%1.png").arg(i + 1))));
            QCOMPARE(loaded, DocumentImageRenderer::renderMap(state, i, false));
        }
    }

    Palette::setActivePalette(savedPalette);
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
        QVERIFY(!state.setTilePropertiesDirect(
            { QSize(2, 2), 1, static_cast<State::TileLayoutMode>(2), 10 }));
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 256);
    }

    // 2. Formula (2x2, interleaved=1) -> Arbitrary (2x2, 300): seeds 0..63 & zero-pads 64..299.
    State state(QString(), QSize(4, 1));
    QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 10U, 50U, 63U }));
    state.clearUndoStack();

    const uint64_t revBefore = state.tileTableRevision();
    state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
    QVERIFY(state.isArbitraryTileLayout());
    QCOMPARE(state.maxTiles(), 300);
    QCOMPARE(state.tileTable().size(), static_cast<size_t>(300 * 4));
    QVERIFY(state.tileTableRevision() > revBefore);

    for (int t = 0; t < 64; ++t) {
        QCOMPARE(state.getTileCharIndex(t, 0, 0), t * 4 + 0);
        QCOMPARE(state.getTileCharIndex(t, 1, 0), t * 4 + 1);
        QCOMPARE(state.getTileCharIndex(t, 0, 1), t * 4 + 2);
        QCOMPARE(state.getTileCharIndex(t, 1, 1), t * 4 + 3);
    }
    for (int t = 64; t < 300; ++t) {
        QCOMPARE(state.getTileCharIndex(t, 0, 0), 0);
        QCOMPARE(state.getTileCharIndex(t, 1, 1), 0);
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
        QSignalSpy spyMap(&state, &State::mapContentUpdated);
        state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 200 });
        QCOMPARE(state.maxTiles(), 200);
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 199U, 199U, 199U }));
        QVERIFY(spyMap.count() >= 1);

        state.undo();
        QCOMPARE(state.maxTiles(), 300);
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 255U, 256U, 299U }));
        QCOMPARE(state.tileTable(), table2x2_300);
    }

    // 5. Arbitrary (2x2, 300) -> Formula (2x2, interleaved=1): clamps map cells >= 64 to 63, clears _tileTable, undo restores both!
    {
        QSignalSpy spyMap(&state, &State::mapContentUpdated);
        state.setTileProperties({ QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 64);
        QVERIFY(state.tileTable().empty());
        QCOMPARE(state.map(), (State::MapBuffer { 0U, 63U, 63U, 63U }));
        QVERIFY(spyMap.count() >= 1);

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

    const int tileIdx = 3;
    state.setTileCharIndex(tileIdx, 0, 0, 0x05, false);
    state.clearUndoStack();
    QCOMPARE(state.getTileCharIndex(tileIdx, 0, 0), 0x05);

    // No-op when setting identical char or out-of-bounds tile/subcell/char.
    state.setTileCharIndex(tileIdx, 0, 0, 0x05, false);
    state.setTileCharIndex(-1, 0, 0, 0x10, false);
    state.setTileCharIndex(10, 0, 0, 0x10, false);
    state.setTileCharIndex(tileIdx, 2, 0, 0x10, false);
    state.setTileCharIndex(tileIdx, 0, 2, 0x10, false);
    state.setTileCharIndex(tileIdx, 0, 0, 256, false);
    QCOMPARE(state.undoStack()->count(), 0);

    QSignalSpy spyComp(&state, &State::tileCompositionUpdated);
    const uint64_t rev0 = state.tileTableRevision();

    // Coalesced stroke revisiting (0, 0): 0x05 -> 0x10 -> (1,0)=0x11 -> (0,0)=0x22.
    state.setTileCharIndex(tileIdx, 0, 0, 0x10, false);
    const uint64_t rev1 = state.tileTableRevision();
    QVERIFY(rev1 > rev0);
    state.setTileCharIndex(tileIdx, 1, 0, 0x11, true);
    const uint64_t rev2 = state.tileTableRevision();
    QVERIFY(rev2 > rev1);
    state.setTileCharIndex(tileIdx, 0, 0, 0x22, true);
    const uint64_t rev3 = state.tileTableRevision();
    QVERIFY(rev3 > rev2);

    QCOMPARE(state.undoStack()->count(), 1);
    QCOMPARE(state.getTileCharIndex(tileIdx, 0, 0), 0x22);
    QCOMPARE(state.getTileCharIndex(tileIdx, 1, 0), 0x11);
    QCOMPARE(spyComp.count(), 3);
    QCOMPARE(spyComp.at(0).at(0).toInt(), tileIdx);

    // Reverse-order undo MUST restore (0, 0) to 0x05 (NOT intermediate 0x10!) and (1, 0) to 0x00.
    state.undo();
    QCOMPARE(state.getTileCharIndex(tileIdx, 0, 0), 0x05);
    QCOMPARE(state.getTileCharIndex(tileIdx, 1, 0), 0x00);

    state.redo();
    QCOMPARE(state.getTileCharIndex(tileIdx, 0, 0), 0x22);
    QCOMPARE(state.getTileCharIndex(tileIdx, 1, 0), 0x11);

    // Subsequent discrete click (mergeable=false) does NOT merge into prior drag command.
    state.setTileCharIndex(tileIdx, 0, 1, 0x33, false);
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
    State maxCapState;
    QVERIFY(maxCapState.setTilePropertiesDirect(
        { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
    maxCapState.clearUndoStack();
    maxCapState.tileAdd();
    maxCapState.tileDuplicate(0);
    QCOMPARE(maxCapState.maxTiles(), State::kMaxArbitraryTiles);
    QCOMPARE(maxCapState.undoStack()->count(), 0);

    State minFloorState;
    QVERIFY(minFloorState.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
    minFloorState.clearUndoStack();
    minFloorState.tileDelete(0);
    QCOMPARE(minFloorState.maxTiles(), 1);
    QCOMPARE(minFloorState.undoStack()->count(), 0);

    State formulaState;
    formulaState.tileAdd();
    formulaState.tileDuplicate(0);
    formulaState.tileDelete(0);
    QCOMPARE(formulaState.undoStack()->count(), 0);

    // 5. Signal ordering regression: tilePropertiesUpdated must emit BEFORE tileIndexUpdated
    //    with updated maxTiles() on tileAdd(), tileDuplicate() at end, and DeleteTileCommand::undo().
    {
        State sigState;
        QVERIFY(sigState.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 3 }));
        sigState.setTileIndex(2);
        sigState.clearUndoStack();

        struct SignalTraceEntry {
            QString signal;
            int maxTilesAtEmit = 0;
            int tileIndexArg = -1;
        };
        std::vector<SignalTraceEntry> trace;
        QObject::connect(&sigState, &State::tilePropertiesUpdated, &sigState, [&]() {
            trace.push_back({ QStringLiteral("props"), sigState.maxTiles(), sigState.getTileIndex() });
        });
        QObject::connect(&sigState, &State::tileIndexUpdated, &sigState, [&](int idx) {
            trace.push_back({ QStringLiteral("index"), sigState.maxTiles(), idx });
        });

        // 5a. tileAdd() -> 4 tiles, selects index 3
        trace.clear();
        sigState.tileAdd();
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].maxTilesAtEmit, 4);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].maxTilesAtEmit, 4);
        QCOMPARE(trace[1].tileIndexArg, 3);

        // 5b. tileDuplicate(3) at end -> 5 tiles, selects index 4
        trace.clear();
        sigState.tileDuplicate(3);
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].maxTilesAtEmit, 5);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].maxTilesAtEmit, 5);
        QCOMPARE(trace[1].tileIndexArg, 4);

        // 5c. tileDelete(4) -> 4 tiles, selects 3; then undo() (DeleteTileCommand::undo()) -> 5 tiles, selects 4
        trace.clear();
        sigState.tileDelete(4);
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].maxTilesAtEmit, 4);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].maxTilesAtEmit, 4);
        QCOMPARE(trace[1].tileIndexArg, 3);

        trace.clear();
        sigState.undo();
        QCOMPARE(trace.size(), static_cast<size_t>(2));
        QCOMPARE(trace[0].signal, QStringLiteral("props"));
        QCOMPARE(trace[0].maxTilesAtEmit, 5);
        QCOMPARE(trace[1].signal, QStringLiteral("index"));
        QCOMPARE(trace[1].maxTilesAtEmit, 5);
        QCOMPARE(trace[1].tileIndexArg, 4);
    }
}

void TestStateAndCommands::testDetachSharedTileCharsCommandHiResAndEcm()
{
    // 1. Hi-Res / Multicolor: Tile 0 = {1, 2, 2, 3} where 1 is shared with Tile 1 and 2 repeats internally.
    {
        State state;
        state.resetCharsetBuffer();
        State::CharsetBuffer seeded = State::makeDefaultCharsetBuffer();
        for (int c = 0; c <= 10; ++c) {
            seeded[static_cast<size_t>(c) * 8U] = static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(c));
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
        for (int t = 0; t < 255; ++t) {
            state.setTileCharIndex(t, 0, 0, t, false);
        }
        // Only slot 255 is free; Tile 255 shares char 1 with Tile 1.
        state.setTileCharIndex(255, 0, 0, 1, false);
        QCOMPARE(state.charUsageCount(255), 0);

        State twoCellState;
        QVERIFY(twoCellState.setTilePropertiesDirect({ QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 129 }));
        for (int t = 0; t < 127; ++t) {
            twoCellState.setTileCharIndex(t, 0, 0, t * 2, false);
            twoCellState.setTileCharIndex(t, 1, 0, t * 2 + 1, false);
        }
        // Used: 0..253. Free: 254, 255 (2 slots). Tile 127 uses {0, 1} (both shared), Tile 128 uses {2, 254}.
        twoCellState.setTileCharIndex(127, 0, 0, 0, false);
        twoCellState.setTileCharIndex(127, 1, 0, 1, false);
        twoCellState.setTileCharIndex(128, 0, 0, 2, false);
        twoCellState.setTileCharIndex(128, 1, 0, 254, false);
        // Now ONLY slot 255 is free, while Tile 127 has 2 shared cells.
        twoCellState.clearUndoStack();
        QCOMPARE(twoCellState.tileDetachSharedChars(127), 1);
        QCOMPARE(twoCellState.getTileCharIndex(127, 0, 0), 255);
        QCOMPARE(twoCellState.getTileCharIndex(127, 1, 0), 1);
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
        const int newChar = state.getTileCharIndex(0, 1, 0);
        QCOMPARE(newChar & 0xC0, 0xC0); // bank 3 preserved!
        const int freePhys = newChar & 0x3F;
        QVERIFY(freePhys >= 2 && freePhys < 64);
        QCOMPARE(state.charset()[static_cast<size_t>(freePhys) * 8U], static_cast<uint8_t>(0x5AU));
        QVERIFY(!state.hasAliasedSubChars(0));

        state.undo();
        QCOMPARE(state.getTileCharIndex(0, 1, 0), 193);
        QCOMPARE(state.charset()[static_cast<size_t>(freePhys) * 8U], static_cast<uint8_t>(0U));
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

    State::CopyRange tileCut { };
    tileCut.type = State::CopyRange::TILES;
    tileCut.offset = 0;
    tileCut.blockSize = 1;
    tileCut.count = 1;
    tileCut.tileProperties = state.tileProperties();
    state.cut(tileCut);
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
    QSignalSpy spyRelay(&relay, &ActiveDocumentRelay::tileCompositionUpdated);
    inactive.setTileCharIndex(0, 0, 0, 99, false);
    QCOMPARE(spyRelay.count(), 0);
    state.setTileCharIndex(4, 0, 0, 88, false);
    QCOMPARE(spyRelay.count(), 1);
    QCOMPARE(spyRelay.first().at(0).toInt(), 4);

    // 6. copyState() increments _tileTableRevision; reset() clears _tileTable and resets ExportProperties.
    State dst;
    dst.copyState(state);
    QCOMPARE(dst.tileTable(), state.tileTable());
    QVERIFY(dst.tileTableRevision() != state.tileTableRevision());

    dst.reset();
    QVERIFY(!dst.isArbitraryTileLayout());
    QVERIFY(dst.tileTable().empty());
    QCOMPARE(dst.tileProperties().size, QSize(1, 1));
    QCOMPARE(dst.exportProperties().addresses[3], static_cast<uint16_t>(0x4800U));
    QCOMPARE(dst.exportProperties().mapWidth, State::MapExportWidth::kAuto);
    QCOMPARE(dst.exportTileColorsByteCount(), static_cast<size_t>(State::kLegacyTileColorsCount));

    // Contrast: Formulaic setCharIndex() continues syncing _tileIndex.
    QVERIFY(dst.setTilePropertiesDirect({ QSize(2, 2), 1 }));
    dst.setTileIndex(0);
    dst.setCharIndex(12);
    QCOMPARE(dst.getTileIndex(), 3);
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
    const int savedPalette = Palette::activePalette();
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
    for (int t = 0; t < State::kMaxArbitraryTiles; ++t) {
        state.setTileCharIndex(t, 0, 0, 0, false);
        state.setTileCharIndex(t, 1, 0, 0, false);
        state.setTileCharIndex(t, 0, 1, 0, false);
        state.setTileCharIndex(t, 1, 1, 0, false);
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

    for (const int tileIdx : { 3, 150, 299 }) {
        const QRect r = cache.sourceRectForTile(tileIdx);
        QCOMPARE(cache.atlasImage().pixelColor(r.topLeft()), Palette::getColor(1));
        QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(r.topLeft()), Palette::getColor(2));
    }
    const QRect r4 = cache.sourceRectForTile(4);
    QCOMPARE(cache.atlasImage().pixelColor(r4.topLeft()), Palette::getColor(0));
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(r4.topLeft()), Palette::getColor(0));

    // 4. Stale _cachedTileTableRevision check: add char 42 to tile 7 without calling sync() first,
    //    then call markTilesDirtyForChars(42, 1, state) -> must rebuild _charToTiles and include tile 7.
    state.setTileCharIndex(7, 0, 0, 42, false);
    state.tilePaint(7, QPoint(1, 0), State::PEN_FOREGROUND, false);
    cache.markTilesDirtyForChars(42, 1, state);
    cache.sync(state);
    QCOMPARE(cache.lastSyncedTileCount(), 4);
    QCOMPARE(cache.atlasImage().pixelColor(cache.sourceRectForTile(7).topLeft() + QPoint(1, 0)), Palette::getColor(1));
    QCOMPARE(cache.atlasImageForColor(state, 2).pixelColor(cache.sourceRectForTile(7).topLeft() + QPoint(1, 0)), Palette::getColor(2));

    Palette::setActivePalette(savedPalette);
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
    QVERIFY(state.screenColorMaps().empty());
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
    State::CharsetBuffer bmCharset = State::makeDefaultCharsetBuffer(1000);
    bmCharset[999U * 8U] = 0xA5U;
    State::TileColorsBuffer bmColors = State::makeDefaultTileColorsBuffer(1500);
    bmColors[1200] = 0x0EU;
    State::TileScreenColorsBuffer bmScreenColors = State::makeDefaultTileScreenColorsBuffer(1500);
    bmScreenColors[1200] = 0x72U;
    State::TileProperties bmProps { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1500 };
    std::vector<uint16_t> bmTable(1500U, uint16_t { 0U });
    bmTable[1200] = 999U;
    State::MapBuffer bmMap(40U * 25U, uint16_t { 1200U });
    State::ScreenColorMapBuffer bmScreenMap(40U * 25U, uint8_t { 0x3AU });

    // Reject 1000-char charset for Text mode without mutating existing state.
    State atomicState;
    QVERIFY(!atomicState.assignImportedBuffers(
        bmCharset,
        bmColors,
        QSize(40, 25),
        { bmMap },
        { },
        bmProps,
        bmTable,
        State::CHARACTER_MODE_HIRES,
        bmScreenColors,
        { bmScreenMap }));
    QCOMPARE(atomicState.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(atomicState.activeCharCount(), 256);
    QVERIFY(atomicState.screenColorMaps().empty());

    // Reject out-of-range tileTable char index (>= 1000) without mutating.
    std::vector<uint16_t> badTable = bmTable;
    badTable[10] = 1000U;
    QVERIFY(!atomicState.assignImportedBuffers(
        bmCharset,
        bmColors,
        QSize(40, 25),
        { bmMap },
        { },
        bmProps,
        badTable,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bmScreenColors,
        { bmScreenMap }));
    QCOMPARE(atomicState.characterMode(), State::CHARACTER_MODE_HIRES);

    // Valid Bitmap commit succeeds atomically.
    QVERIFY(atomicState.assignImportedBuffers(
        bmCharset,
        bmColors,
        QSize(40, 25),
        { bmMap },
        { },
        bmProps,
        bmTable,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        bmScreenColors,
        { bmScreenMap }));
    QCOMPARE(atomicState.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(atomicState.activeCharCount(), 1000);
    QCOMPARE(atomicState.maxTiles(), 1500);
    QCOMPARE(atomicState.getTileCharIndex(1200, 0, 0), 999);
    QCOMPARE(atomicState.charset()[999U * 8U], uint8_t { 0xA5U });
    QCOMPARE(atomicState.getScreenColorForTile(1200), uint8_t { 0x72U });
    QCOMPARE(atomicState.getScreenColorFromMap(0, QPoint(5, 5)), static_cast<int>(0x3AU));

    // ExportProperties 5th address & feature masks.
    QCOMPARE(atomicState.exportProperties().addresses[4], uint16_t { 0x4C00U });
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
    State::CopyRange mapRange { };
    mapRange.type = State::CopyRange::MAP;
    mapRange.offset = 0;
    mapRange.blockSize = 2;
    mapRange.skip = 4;
    mapRange.count = 2;
    const ClipboardPayload copied = ClipboardCodec::fromStateSelection(state, mapRange);
    QCOMPARE(copied.mapScreenColors.size(), static_cast<size_t>(4));
    QCOMPARE(copied.mapScreenColors[0], uint8_t { 0x6EU });

    state.cut(mapRange);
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
    // 1. Text -> Bitmap -> Undo restores empty _screenColorMaps and Hi-Res mode.
    {
        State state(QString(), QSize(4, 4));
        QVERIFY(state.screenColorMaps().empty());
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.screenColorMaps().size(), static_cast<size_t>(1));
        state.undo();
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QVERIFY(state.screenColorMaps().empty());
    }

    // 2. Bitmap (1000 chars, 16-bit _tileTable) -> Text -> Undo -> Redo is 100% lossless!
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1000);
    charset[700U * 8U] = 0xAAU;
    charset[999U * 8U] = 0x55U;
    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer(400);
    colors[350] = 0x0DU;
    State::TileScreenColorsBuffer screenColors = State::makeDefaultTileScreenColorsBuffer(400);
    screenColors[350] = 0xB3U;
    State::TileProperties props { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 400 };
    std::vector<uint16_t> table(400U * 2U, uint16_t { 0U });
    table[350U * 2U + 0U] = 700U;
    table[350U * 2U + 1U] = 999U;
    State::MapBuffer map(4U * 4U, uint16_t { 350U });
    State::ScreenColorMapBuffer screenMap(4U * 4U, uint8_t { 0x4CU });

    QVERIFY(state.assignImportedBuffers(
        charset,
        colors,
        QSize(4, 4),
        { map },
        { },
        props,
        table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        screenColors,
        { screenMap }));

    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.activeCharCount(), 256);
    QVERIFY(state.screenColorMaps().empty());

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
    State::CopyRange charsRange { };
    charsRange.type = State::CopyRange::CHARS;
    charsRange.offset = 700;
    charsRange.blockSize = 1;
    charsRange.skip = 0;
    charsRange.count = 1;
    const ClipboardPayload copiedChar = ClipboardCodec::fromStateSelection(state, charsRange);
    state.paste(800, copiedChar);
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });
    QCOMPARE(state.getScreenColorForTile(800), uint8_t { 0xE5U });
    state.undo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0x00U });
    state.redo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });
    QCOMPARE(state.getScreenColorForTile(800), uint8_t { 0xE5U });

    State::CopyRange cutCharRange = charsRange;
    cutCharRange.offset = 800;
    state.cut(cutCharRange);
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0x00U });
    state.undo();
    QCOMPARE(state.charset()[800U * 8U], uint8_t { 0xAAU });

    // 5. setMulticolorMode(false) from Bitmap mode -> undo() restores full 1000-char Bitmap state losslessly.
    state.setMulticolorMode(false);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.activeCharCount(), 256);
    QVERIFY(state.screenColorMaps().empty());
    state.undo();
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.activeCharCount(), 1000);
    QCOMPARE(state.charset()[999U * 8U], uint8_t { 0x55U });
    QCOMPARE(state.getTileCharIndex(350, 1, 0), 999);
    QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x4C);

    // 6. assignImportedBuffers with Text targetMode always keeps _screenColorMaps empty even if caller passed one.
    {
        State textState;
        State::CharsetBuffer textCharset = State::makeDefaultCharsetBuffer(256);
        State::TileColorsBuffer textColors = State::makeDefaultTileColorsBuffer();
        State::MapBuffer textMap(4U * 4U, uint16_t { 0U });
        State::ScreenColorMapBuffer extraScreenMap(4U * 4U, uint8_t { 0xABU });
        QVERIFY(textState.assignImportedBuffers(
            textCharset,
            textColors,
            QSize(4, 4),
            { textMap },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_HIRES,
            { },
            { extraScreenMap }));
        QVERIFY(textState.screenColorMaps().empty());
    }

    // 7. Growing >1024 Arbitrary tiles after setCharacterModeDirect(BITMAP_MULTICOLOR) safely resizes color buffers.
    {
        State directBm;
        directBm.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QVERIFY(directBm.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1500 }));
        QCOMPARE(directBm.maxTiles(), 1500);
        directBm.tileDuplicate(1499);
        QCOMPARE(directBm.maxTiles(), 1501);
        directBm.tileDelete(1500);
        QCOMPARE(directBm.maxTiles(), 1500);
    }
}

void TestStateAndCommands::testDocumentImageRendererAndTileAtlasCacheBitmapModes()
{
    const int savedPalette = Palette::activePalette();
    Palette::setActivePalette(0);

    // 1. Bitmap Hi-Res: 300 chars (10 charset rows -> 256x80), GLOBAL / PER_TILE / PER_CHAR + transparent bg.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(300);
        // Char 299: row 0 = 0xAA (10101010 -> bit7=1 VmxHi, bit6=0 VmxLo).
        charset[299U * 8U + 0U] = 0xAAU;
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(300);
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(300);
        tileScreenColors[299] = 0x72U; // VmxHi = 7 (Yellow), VmxLo = 2 (Red)
        State::MapBuffer map(2U, uint16_t { 299U });
        State::ScreenColorMapBuffer screenMap = { 0xE6U, 0x3AU }; // cell0: 14/6, cell1: 3/10

        QVERIFY(state.assignImportedBuffers(
            charset,
            tileColors,
            QSize(2, 1),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            tileScreenColors,
            { screenMap }));
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 1U); // Global VmxHi = 1
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 0U); // Global VmxLo = 0

        // GLOBAL mode: renderCharset dynamic rows = ceil(300/32) = 10 -> 256x80.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        const QImage csImg = DocumentImageRenderer::renderCharset(state, false);
        QCOMPARE(csImg.size(), QSize(256, 80));
        // Char 299 is at col = 299 % 32 = 11, row = 299 / 32 = 9.
        QCOMPARE(csImg.pixelColor(11 * 8 + 0, 9 * 8 + 0), Palette::getColor(1));
        QCOMPARE(csImg.pixelColor(11 * 8 + 1, 9 * 8 + 0), Palette::getColor(0));

        // PER_TILE mode: renderTileset uses tileScreenColors[299] = 0x72.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        const QImage tsImg = DocumentImageRenderer::renderTileset(state, false);
        QCOMPARE(tsImg.pixelColor(11 * 8 + 0, 9 * 8 + 0), Palette::getColor(7));
        QCOMPARE(tsImg.pixelColor(11 * 8 + 1, 9 * 8 + 0), Palette::getColor(2));

        // PER_CHAR mode: renderMap uses screenColorMaps per cell; transparentBackground clears bit 0.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        const QImage mapImg = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(mapImg.size(), QSize(16, 8));
        QCOMPARE(mapImg.pixelColor(0, 0), Palette::getColor(14));
        QCOMPARE(mapImg.pixelColor(1, 0), Palette::getColor(6));
        QCOMPARE(mapImg.pixelColor(8, 0), Palette::getColor(3));
        QCOMPARE(mapImg.pixelColor(9, 0), Palette::getColor(10));

        const QImage mapTrans = DocumentImageRenderer::renderMap(state, true);
        QCOMPARE(mapTrans.pixelColor(0, 0), Palette::getColor(14));
        QCOMPARE(mapTrans.pixelColor(1, 0).alpha(), 0);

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
        constexpr int kTiles = 1200;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(kTiles);
        // Char 1199: row 0 = 0x1B = 00 01 10 11 -> $D021, VmxHi, VmxLo, CmxLo.
        charset[1199U * 8U + 0U] = 0x1BU;
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(kTiles);
        tileColors[1199] = 14U; // Light Blue (> 7, MUST NOT be masked to 6!)
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(kTiles);
        tileScreenColors[1199] = 0x5CU; // VmxHi = 5, VmxLo = 12
        std::vector<uint16_t> tileTable(static_cast<size_t>(kTiles), uint16_t { 0U });
        for (int i = 0; i < kTiles; ++i) {
            tileTable[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        State::MapBuffer map = { 1199U };
        State::ColorMapBuffer colorMap = { 13U }; // Light Green (> 7!)
        State::ScreenColorMapBuffer screenMap = { 0x89U }; // VmxHi = 8, VmxLo = 9

        QVERIFY(state.assignImportedBuffers(
            charset,
            tileColors,
            QSize(1, 1),
            { map },
            { colorMap },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, kTiles },
            tileTable,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            tileScreenColors,
            { screenMap }));
        state.setPenColorDirect(State::PEN_BACKGROUND, 2U); // $D021 = Red
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        // DocumentImageRenderer PER_TILE check (full 4-bit CmxLo = 14).
        const QImage mapPerTile = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(mapPerTile.pixelColor(0, 0), Palette::getColor(2)); // 00 -> $D021
        QCOMPARE(mapPerTile.pixelColor(2, 0), Palette::getColor(5)); // 01 -> VmxHi
        QCOMPARE(mapPerTile.pixelColor(4, 0), Palette::getColor(12)); // 10 -> VmxLo
        QCOMPARE(mapPerTile.pixelColor(6, 0), Palette::getColor(14)); // 11 -> CmxLo (14, not 6!)

        // TileAtlasCache: 1200 tiles -> 64 columns, pixel parity, reverse index for char 1199.
        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.columns(), 64);
        QCOMPARE(cache.lastSyncedTileCount(), kTiles);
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
        const QImage mapPerChar = DocumentImageRenderer::renderMap(state, false);
        QCOMPARE(mapPerChar.pixelColor(0, 0), Palette::getColor(2));
        QCOMPARE(mapPerChar.pixelColor(2, 0), Palette::getColor(8));
        QCOMPARE(mapPerChar.pixelColor(4, 0), Palette::getColor(9));
        QCOMPARE(mapPerChar.pixelColor(6, 0), Palette::getColor(13));

        const QImage& fallbackAtlas = cache.atlasImageForColor(state, 13);
        QCOMPARE(fallbackAtlas.size(), cache.atlasImage().size());
        for (int c = 0; c < 16; ++c) {
            QVERIFY(!cache.isColorLayerInitialized(c));
        }
    }

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testSmallBitmapToTextAndEcmNormalizesBuffersAndUndoRestoresLosslessly()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    constexpr int kSmallChars = 52;
    State::CharsetBuffer smallCharset(static_cast<size_t>(kSmallChars * 8), uint8_t { 0U });
    for (size_t i = 0U; i < smallCharset.size(); ++i) {
        smallCharset[i] = static_cast<uint8_t>((i * 29U + 7U) & 0xFFU);
    }
    State::TileColorsBuffer smallTileColors(static_cast<size_t>(kSmallChars), uint8_t { 5U });
    smallTileColors[0] = 3U;
    smallTileColors[51] = 14U;
    State::TileScreenColorsBuffer smallScreenColors(static_cast<size_t>(kSmallChars), uint8_t { 0x62U });
    smallScreenColors[0] = 0xE6U;
    smallScreenColors[51] = 0x10U;
    const State::MapBuffer map(40U * 25U, uint16_t { 0U });

    State state;
    QVERIFY(state.assignImportedBuffers(
        smallCharset,
        smallTileColors,
        QSize(40, 25),
        { map },
        { },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_BITMAP_HIRES,
        smallScreenColors,
        { }));
    state.clearUndoStack();

    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset().size(), static_cast<size_t>(kSmallChars * 8));
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxBitmapTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxBitmapTiles));

    const State::CharsetBuffer origCharset = state.charset();
    const State::TileColorsBuffer origTileColors = state.tileColors();
    const State::TileScreenColorsBuffer origTileScreenColors = state.tileScreenColors();
    const std::vector<State::ScreenColorMapBuffer> origScreenColorMaps = state.screenColorMaps();

    // 1. Switch 52-char Bitmap Hi-Res -> Text Hi-Res: buffers must normalize to 2048 B / 1024 entries.
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(std::memcmp(state.charset().data(), origCharset.data(), origCharset.size()), 0);
    for (size_t i = origCharset.size(); i < state.charset().size(); ++i) {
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
    const QString hiresPath = tempDir.filePath(QStringLiteral("small_bitmap_to_hires.vchar64proj"));
    const vchar64::Result<void> saveHires = state.saveProject(hiresPath);
    QVERIFY2(saveHires.isOk(), saveHires.isOk() ? "" : qPrintable(saveHires.error().detail));

    State reloadedHires;
    const vchar64::Result<vchar64::ImportReport> loadHires = reloadedHires.openFile(hiresPath);
    QVERIFY2(loadHires.isOk(), loadHires.isOk() ? "" : qPrintable(loadHires.error().detail));
    QCOMPARE(reloadedHires.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(reloadedHires.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(reloadedHires.charset(), state.charset());

    // Undo must restore the exact 52-char Bitmap buffer losslessly.
    state.undo();
    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset(), origCharset);
    QCOMPARE(state.tileColors(), origTileColors);
    QCOMPARE(state.tileScreenColors(), origTileScreenColors);
    QCOMPARE(state.screenColorMaps(), origScreenColorMaps);

    // 2. Switch 52-char Bitmap Hi-Res -> ECM: buffers must normalize to 2048 B (>= 512 B ECM export).
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(state.exportCharsetByteCount(), static_cast<size_t>(State::ECM_CHAR_BUFFER_SIZE));
    QVERIFY(state.exportCharsetByteCount() <= state.charset().size());
    QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(state.tileScreenColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));

    const QString ecmPath = tempDir.filePath(QStringLiteral("small_bitmap_to_ecm.vchar64proj"));
    const vchar64::Result<void> saveEcm = state.saveProject(ecmPath);
    QVERIFY2(saveEcm.isOk(), saveEcm.isOk() ? "" : qPrintable(saveEcm.error().detail));

    State reloadedEcm;
    const vchar64::Result<vchar64::ImportReport> loadEcm = reloadedEcm.openFile(ecmPath);
    QVERIFY2(loadEcm.isOk(), loadEcm.isOk() ? "" : qPrintable(loadEcm.error().detail));
    QCOMPARE(reloadedEcm.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
    QCOMPARE(reloadedEcm.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));

    // Undo again restores the exact 52-char Bitmap buffer losslessly.
    state.undo();
    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(state.charset(), origCharset);
    QCOMPARE(state.tileColors(), origTileColors);
    QCOMPARE(state.tileScreenColors(), origTileScreenColors);
    QCOMPARE(state.screenColorMaps(), origScreenColorMaps);
}

void TestStateAndCommands::testInterleavedMaxCeiling255EnforcementAndRoundTrip()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QCOMPARE(State::kMaxInterleaved, 255);

    // 1. Text Hi-Res: interleaved == 256 must be rejected; interleaved == 255 must round-trip via v5.
    {
        State textState;
        QVERIFY(!textState.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 256, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(textState.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 255, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(textState.tileProperties().interleaved, 255);

        const QString textPath = tempDir.filePath(QStringLiteral("interleaved_255_text.vchar64proj"));
        const vchar64::Result<void> saveRes = textState.saveProject(textPath);
        QVERIFY2(saveRes.isOk(), saveRes.isOk() ? "" : qPrintable(saveRes.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> loadRes = reloaded.openFile(textPath);
        QVERIFY2(loadRes.isOk(), loadRes.isOk() ? "" : qPrintable(loadRes.error().detail));
        QCOMPARE(reloaded.tileProperties().interleaved, 255);
    }

    // 2. Bitmap Hi-Res (1,000 chars): interleaved == 256 and 500 must be rejected; 255 must round-trip via v6.
    {
        State bitmapState;
        constexpr int kChars = 1000;
        const State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(kChars);
        const State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(kChars);
        const State::TileScreenColorsBuffer screenColors = State::makeDefaultTileScreenColorsBuffer(kChars);
        const State::MapBuffer map(40U * 25U, uint16_t { 0U });
        QVERIFY(bitmapState.assignImportedBuffers(
            charset,
            tileColors,
            QSize(40, 25),
            { map },
            { },
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            screenColors,
            { }));

        QVERIFY(!bitmapState.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 256, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!bitmapState.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 500, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(bitmapState.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 255, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(bitmapState.tileProperties().interleaved, 255);

        const QString bitmapPath = tempDir.filePath(QStringLiteral("interleaved_255_bitmap.vchar64proj"));
        const vchar64::Result<void> saveRes = bitmapState.saveProject(bitmapPath);
        QVERIFY2(saveRes.isOk(), saveRes.isOk() ? "" : qPrintable(saveRes.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> loadRes = reloaded.openFile(bitmapPath);
        QVERIFY2(loadRes.isOk(), loadRes.isOk() ? "" : qPrintable(loadRes.error().detail));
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
    const int outsideBefore = state.getScreenColorFromMap(QPoint(0, 0));
    state.clearUndoStack();

    QSignalSpy mapSpy(&state, &State::mapContentUpdated);

    // Paint VmxHi (0xF0U mask) over the 2x2 rect in a single command.
    const QRect rect(1, 1, 2, 2);
    state.screenColorMapPaint(rect, uint8_t { 0xA0U }, uint8_t { 0xF0U });
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(mapSpy.count(), 1);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xA2);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xA4);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xA6);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xA8);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), outsideBefore);

    // Paint VmxLo (0x0FU mask) over the same 2x2 rect in a single command.
    state.screenColorMapPaint(rect, uint8_t { 0x0BU }, uint8_t { 0x0FU });
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(mapSpy.count(), 2);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 1)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(1, 2)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(2, 2)), 0xAB);
    QCOMPARE(state.getScreenColorFromMap(QPoint(0, 0)), outsideBefore);

    // No-op masked paints (already matching or zero mask) push nothing.
    state.screenColorMapPaint(rect, uint8_t { 0x0BU }, uint8_t { 0x0FU });
    state.screenColorMapPaint(rect, uint8_t { 0xFFU }, uint8_t { 0x00U });
    QCOMPARE(state.getUndoStack()->count(), 2);
    QCOMPARE(mapSpy.count(), 2);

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
    for (int idx = 0; idx < 3; ++idx) {
        state.setMapIndex(idx);
        state.setColorForPen(State::PEN_FOREGROUND, idx + 1);
        state.mapPaint(QPoint(0, 0), 10 + idx, false);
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
    State src;
    State::TileProperties props { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
    src.setTileProperties(props);
    src.setTileCharIndex(0, 0, 0, 5, false);
    src.setTileCharIndex(0, 1, 0, 6, false);
    src.setTileCharIndex(0, 0, 1, 7, false);
    src.setTileCharIndex(0, 1, 1, 8, false);
    src.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false); // writes into char 5

    State::CopyRange copy_range { };
    copy_range.offset = 0;
    copy_range.blockSize = 1;
    copy_range.count = 1;
    copy_range.skip = 0;
    copy_range.sourceRowWidth = 1;
    copy_range.type = State::CopyRange::TILES;
    copy_range.tileProperties = src.getTileProperties();
    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(src, copy_range);

    State dst;
    dst.setTileProperties(props);
    // Give char 5 in dst a distinct pixel pattern that must NOT be overwritten.
    dst.setTileCharIndex(2, 0, 0, 5, false);
    dst.tilePaint(2, QPoint(7, 7), State::PEN_FOREGROUND, false);
    const QByteArray dst_char5_before(reinterpret_cast<const char*>(dst.getCharAtIndex(5)), 8);
    dst.clearUndoStack();

    dst.paste(1, payload, /*tileRefsOnly=*/true);
    QCOMPARE(dst.getTileCharIndex(1, 0, 0), 5);
    QCOMPARE(dst.getTileCharIndex(1, 1, 0), 6);
    QCOMPARE(dst.getTileCharIndex(1, 0, 1), 7);
    QCOMPARE(dst.getTileCharIndex(1, 1, 1), 8);
    // Destination char 5 pixels must remain completely untouched.
    const QByteArray dst_char5_after(reinterpret_cast<const char*>(dst.getCharAtIndex(5)), 8);
    QCOMPARE(dst_char5_after, dst_char5_before);

    // Undo restores tile 1's prior char references.
    dst.undo();
    QVERIFY(dst.getTileCharIndex(1, 0, 0) != 5);
}

void TestStateAndCommands::test32x32ArbitraryTilesAndCommandsUndoRedo()
{
    QCOMPARE(State::MAX_TILE_WIDTH, 32);
    QCOMPARE(State::MAX_TILE_HEIGHT, 32);
    QCOMPARE(State::kMaxTileArea, 1024);

    // 1. Validate tile dimension boundary checks (1..32 x 1..32 accepted; 0 or 33 rejected).
    {
        State boundsState;
        QVERIFY(boundsState.setTilePropertiesDirect(State::TileProperties { QSize(32, 32), 1 }));
        QVERIFY(boundsState.setTilePropertiesDirect(State::TileProperties { QSize(16, 25), 1 }));
        QVERIFY(boundsState.setTilePropertiesDirect(State::TileProperties { QSize(32, 1), 1 }));
        QVERIFY(boundsState.setTilePropertiesDirect(State::TileProperties { QSize(1, 32), 1 }));
        QVERIFY(!boundsState.setTilePropertiesDirect(State::TileProperties { QSize(33, 1), 1 }));
        QVERIFY(!boundsState.setTilePropertiesDirect(State::TileProperties { QSize(1, 33), 1 }));
        QVERIFY(!boundsState.setTilePropertiesDirect(State::TileProperties { QSize(0, 32), 1 }));
        QVERIFY(!boundsState.setTilePropertiesDirect(State::TileProperties { QSize(32, 0), 1 }));
    }

    // 2. 32x32 Arbitrary Bitmap Hi-Res: PaintTileCommand (mergeable), RotateTileCommand, and ClearTileCommand.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(1024);
        State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(2);
        State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(2);
        std::vector<uint16_t> tileTable(2U * 1024U, uint16_t { 0U });
        for (size_t cell = 0U; cell < 1024U; ++cell) {
            tileTable[cell] = static_cast<uint16_t>(cell);
            tileTable[1024U + cell] = static_cast<uint16_t>(1023U - cell);
        }
        QVERIFY(state.assignImportedBuffers(
            charset,
            tileColors,
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tileTable,
            State::CHARACTER_MODE_BITMAP_HIRES,
            tileScreenColors,
            { State::ScreenColorMapBuffer(2U, State::kDefaultScreenColor) }));
        state.clearUndoStack();

        const State::CharsetBuffer baselineCharset = state.charset();

        // PaintTileCommand: mergeable stroke at top-left (0, 0) and bottom-right (255, 255).
        state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, true);
        state.tilePaint(0, QPoint(255, 255), State::PEN_FOREGROUND, true);
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.charset()[0U], uint8_t { 0x80U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        state.undo();
        QCOMPARE(state.charset(), baselineCharset);
        state.redo();
        QCOMPARE(state.charset()[0U], uint8_t { 0x80U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        // Reset to a single top-left pixel (0, 0) and verify RotateTileCommand 90 deg CW twice.
        state.undo();
        state.clearUndoStack();
        state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND, false);
        const State::CharsetBuffer beforeRotate = state.charset();
        QVERIFY(state.canRotateTile(0));

        state.tileRotate(0);
        // (0, 0) -> (255, 0): sub-cell (31, 0) == char 31, row 0, bit 0 (0x01).
        QCOMPARE(state.charset()[0U], uint8_t { 0x00U });
        QCOMPARE(state.charset()[31U * 8U + 0U], uint8_t { 0x01U });
        const State::CharsetBuffer afterRotate1 = state.charset();

        state.tileRotate(0);
        // (255, 0) -> (255, 255): sub-cell (31, 31) == char 1023, row 7, bit 0 (0x01).
        QCOMPARE(state.charset()[31U * 8U + 0U], uint8_t { 0x00U });
        QCOMPARE(state.charset()[1023U * 8U + 7U], uint8_t { 0x01U });

        state.undo();
        QCOMPARE(state.charset(), afterRotate1);
        state.undo();
        QCOMPARE(state.charset(), beforeRotate);
        state.redo();
        QCOMPARE(state.charset(), afterRotate1);

        // ClearTileCommand in Arbitrary mode zeroes tile 0's 1,024-entry _tileTable row and restores on undo.
        const std::vector<uint16_t> beforeClearTable = state.tileTable();
        state.tileClear(0);
        for (size_t cell = 0U; cell < 1024U; ++cell) {
            QCOMPARE(state.tileTable()[cell], uint16_t { 0U });
            QCOMPARE(state.tileTable()[1024U + cell], static_cast<uint16_t>(1023U - cell));
        }
        state.undo();
        QCOMPARE(state.tileTable(), beforeClearTable);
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
        const State::CharsetBuffer afterPaint = state.charset();
        QCOMPARE(static_cast<uint8_t>(afterPaint[0U] & 0x80U), uint8_t { 0x80U });
        state.undo();
        QCOMPARE(state.charset(), seeded);
        state.redo();
        QCOMPARE(state.charset(), afterPaint);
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

    auto verifyAllFourShiftsLossless = [&](const QSize& tile_size, bool multicolor) {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { tile_size, 1, State::TILE_LAYOUT_FORMULA, 0 }));
        if (multicolor) {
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

        auto checkDirection = [&](auto shift_fn) {
            shift_fn(state);
            const State::CharsetBuffer after_shift = state.charset();
            QVERIFY(after_shift != seeded);

            state.undo();
            QCOMPARE(state.charset(), seeded);

            state.redo();
            QCOMPARE(state.charset(), after_shift);

            state.undo();
            QCOMPARE(state.charset(), seeded);
        };

        checkDirection([](State& target) { target.tileShiftLeft(0); });
        checkDirection([](State& target) { target.tileShiftRight(0); });
        checkDirection([](State& target) { target.tileShiftUp(0); });
        checkDirection([](State& target) { target.tileShiftDown(0); });
    };

    // (1) 17x16 Formulaic Text Hi-Res: 17 * 15 = 255, so row 15 has a single valid cell (0, 15) == char 255
    //     and columns 1..16 have 15 valid cells (y = 0..14) while column 0 has 16 valid cells (y = 0..15).
    verifyAllFourShiftsLossless(QSize(17, 16), false);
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
    verifyAllFourShiftsLossless(QSize(18, 15), false);
    verifyAllFourShiftsLossless(QSize(18, 15), true);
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
    verifyAllFourShiftsLossless(QSize(32, 32), false);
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
        State hiresState;
        hiresState.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        QVERIFY(hiresState.setTilePropertiesDirect(State::TileProperties { QSize(10, 10), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QVERIFY(!hiresState.hasAliasedSubChars(0));
        QVERIFY(hiresState.canRotateTile(0));
    }
}

void TestStateAndCommands::testTileAtlasCacheMemoryCapsAndNoAllocSync()
{
    QCOMPARE(TileAtlasCache::kMaxAtlasPixels, 16ULL * 1024ULL * 1024ULL);
    QCOMPARE(TileAtlasCache::kMaxColorLayerPixels, 4ULL * 1024ULL * 1024ULL);

    const int savedPalette = Palette::activePalette();
    Palette::setActivePalette(0);

    auto configureArbitraryState = [](
                                       State& state,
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
        return state.assignImportedBuffers(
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
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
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
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 65));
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
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    cache.sync(state);
    QVERIFY(!cache.atlasImageForColor(state, 2).isNull());
    QVERIFY(cache.isColorLayerInitialized(2));

    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 65));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(!cache.isColorLayerInitialized(2));
    QCOMPARE(cache.atlasImage().size(), QSize(4096, 1280));
    QCOMPARE(cache.lastSyncedTileCount(), 65);

    // (2c) Public clearColorLayers() releases only color layers while preserving base _atlas;
    //      public clear() releases both base _atlas and color layers and marks all tiles dirty.
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 64));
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
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 256));
    QVERIFY(TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));

    // (4) Over 64 MiB base-atlas cap: 257 tiles (72 MiB), 1,024 Text PER_CHAR tiles (256 MiB),
    //     and 4,096 Bitmap tiles (1 GiB) must release _atlas and complete without allocating.
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 257));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(!cache.isTileDirty(0));
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 32, 32, 1024));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_BITMAP_HIRES, 32, 32, 4096));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, false));
    QVERIFY(!TileAtlasCache::canCacheAtlas(state, true));
    cache.sync(state);
    QVERIFY(cache.atlasImage().isNull());
    QCOMPARE(cache.lastSyncedTileCount(), 0);
    QVERIFY(!cache.isTileDirty(0));
    QVERIFY(cache.atlasImageForColor(state, 5).isNull());

    // (5) Shrinking back to 2x2 (4 tiles) resumes normal atlas caching and reverse-index
    //     sibling invalidation on next sync().
    QVERIFY(configureArbitraryState(state, State::CHARACTER_MODE_HIRES, 2, 2, 4));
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
        State overflowState;
        TileAtlasCache overflowCache;
        QVERIFY(configureArbitraryState(overflowState, State::CHARACTER_MODE_HIRES, 17, 16, 1));
        overflowState.setPenColorDirect(State::PEN_BACKGROUND, 6U);
        overflowState.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        overflowCache.sync(overflowState);
        QVERIFY(!overflowCache.atlasImage().isNull());
        const QSize reusedSize = overflowCache.atlasImage().size();

        // In Arbitrary mode, sub-cell (16, 15) references char 0 (all 0xFF = foreground color 1).
        const QRgb fgRgb = qPremultiply(Palette::getColor(1).rgba());
        const QRgb bg6Rgb = qPremultiply(Palette::getColor(6).rgba());
        const QRgb bg2Rgb = qPremultiply(Palette::getColor(2).rgba());
        QCOMPARE(overflowCache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), fgRgb);

        // Switch to Formulaic 17x16 (same atlas dimensions -> buffer reused in place!):
        // sub-cells 0..255 are valid, while sub-cells 256..271 (including (16, 15)) return -1.
        QVERIFY(overflowState.setTilePropertiesDirect(
            State::TileProperties { QSize(17, 16), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        State::CharsetBuffer fullChars(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0xFFU });
        overflowState.setCharsetBytes(fullChars.data(), fullChars.size());
        overflowCache.sync(overflowState);
        QCOMPARE(overflowCache.atlasImage().size(), reusedSize);
        QCOMPARE(overflowCache.atlasImage().pixel(4, 4), fgRgb);
        QCOMPARE(overflowCache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), bg6Rgb);

        // Mutating background pen to color 2 and re-syncing must update overflow cells cleanly.
        overflowState.setPenColorDirect(State::PEN_BACKGROUND, 2U);
        overflowCache.sync(overflowState);
        QCOMPARE(overflowCache.atlasImage().pixel(4, 4), fgRgb);
        QCOMPARE(overflowCache.atlasImage().pixel(16 * 8 + 4, 15 * 8 + 4), bg2Rgb);
    }

    Palette::setActivePalette(savedPalette);
}

void TestStateAndCommands::testDocumentImageRenderer64BitOverflowGuard()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // (1) 4096x4096 map with 32x32 tiles -> 1,048,576 x 1,048,576 px (overflows 32-bit int):
    //     renderMap() returns null QImage and exportPNG() returns ErrorCode::InvalidDimensions.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
        QVERIFY(state.replaceMap(QSize(4096, 4096), State::MapBuffer(4096U * 4096U, uint16_t { 0U })));

        const QImage overflowMap = DocumentImageRenderer::renderMap(state, false);
        QVERIFY(overflowMap.isNull());

        const QString pngPath = tempDir.filePath(QStringLiteral("huge_map.png"));
        const vchar64::Result<void> pngRes = state.exportPNG(
            pngPath,
            /*exportTileset=*/false,
            /*exportMap=*/true,
            /*transparentBackground=*/false,
            /*exportAllMaps=*/false);
        QVERIFY(!pngRes.isOk());
        QCOMPARE(pngRes.error().code, vchar64::ErrorCode::InvalidDimensions);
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
    auto configureBitmapTilesState = [](State& target, int tile_count) {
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
        QVERIFY(configureBitmapTilesState(state4096, 4096));
        QVERIFY(DocumentImageRenderer::renderTileset(state4096, false).isNull());

        State state1025;
        QVERIFY(configureBitmapTilesState(state1025, 1025));
        QVERIFY(DocumentImageRenderer::renderTileset(state1025, false).isNull());
    }

    // (4) Under cap: 64 tiles of 32x32 -> 256 x 16,384 (16 MiB) succeeds cleanly.
    {
        State state64;
        QVERIFY(configureBitmapTilesState(state64, 64));
        const QImage tilesetImg = DocumentImageRenderer::renderTileset(state64, false);
        QVERIFY(!tilesetImg.isNull());
        QCOMPARE(tilesetImg.size(), QSize(256, 16384));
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
    QSignalSpy charColorSpy(&state, &State::charColorUpdated);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 3, 1);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 10, 2);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 5, 3);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 6, 4);
    QCOMPARE(charColorSpy.count(), 4);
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
    const int globalFgBefore = state.getGlobalColorForPen(State::PEN_FOREGROUND);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    state.undo(); // runs while in GLOBAL mode: must revert _charColors[2] -> 2 without touching global pen!
    QCOMPARE(state.charColors()[2], uint8_t { 2U });
    QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), globalFgBefore);
    state.redo(); // runs while in GLOBAL mode: must re-apply _charColors[2] -> 14 without touching global pen!
    QCOMPARE(state.charColors()[2], uint8_t { 14U });
    QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), globalFgBefore);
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
    const std::array<uint8_t, 8> char1_orig = { 0x81U, 0x42U, 0x24U, 0x18U, 0xA5U, 0x5AU, 0xF0U, 0x0FU };
    const std::array<uint8_t, 8> char2_orig = { 0xC3U, 0x3CU, 0x99U, 0x66U, 0x80U, 0x01U, 0xB4U, 0x4BU };
    std::copy(char1_orig.begin(), char1_orig.end(), charset.begin() + 1U * 8U);
    std::copy(char2_orig.begin(), char2_orig.end(), charset.begin() + 2U * 8U);
    state.setCharsetBytes(charset.data(), charset.size());
    state.clearUndoStack();

    const State::CharsetBuffer expected_orig = state.charset();

    // 1. Shift Left while Multicolor sub-char 2 is focused (2-bit shift), then focus Hi-Res sub-char 1 before undo.
    state.setCharIndex(2);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.tileShiftLeft(0);
    QVERIFY(state.charset() != expected_orig);

    state.setCharIndex(1);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.undo();
    QCOMPARE(state.charset(), expected_orig);

    // 2. Shift Right while Multicolor sub-char 2 is focused (2-bit shift), then focus Hi-Res sub-char 1 before undo.
    state.setCharIndex(2);
    QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
    state.tileShiftRight(0);
    QVERIFY(state.charset() != expected_orig);

    state.setCharIndex(1);
    QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
    state.undo();
    QCOMPARE(state.charset(), expected_orig);

    // 3. Reverse focus transition: Shift Left & Right while Hi-Res sub-char 1 is focused (1-bit shift),
    // then switch focus to Multicolor sub-char 2 before undo.
    state.setCharIndex(1);
    state.tileShiftLeft(0);
    QVERIFY(state.charset() != expected_orig);
    state.setCharIndex(2);
    state.undo();
    QCOMPARE(state.charset(), expected_orig);

    state.setCharIndex(1);
    state.tileShiftRight(0);
    QVERIFY(state.charset() != expected_orig);
    state.setCharIndex(2);
    state.undo();
    QCOMPARE(state.charset(), expected_orig);
}

void TestStateAndCommands::testPerCharDefRenderersAndTileAtlasCacheInvalidation()
{
    const std::array<State::CharacterMode, 5> modes = {
        State::CHARACTER_MODE_HIRES,
        State::CHARACTER_MODE_MULTICOLOR,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
    };

    for (const State::CharacterMode mode : modes) {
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
        QImage doc_img(16, 8, QImage::Format_ARGB32);
        doc_img.fill(0U);
        DocumentImageRenderer::drawTileToImage(state, doc_img, 0, 0, 0, 2, 1, false);

        TileAtlasCache cache;
        cache.sync(state);
        QCOMPARE(cache.lastSyncedTileCount(), 2);
        // Zero _colorLayers initialized in PER_CHAR_DEF!
        for (int c = 0; c < 16; ++c) {
            QVERIFY(!cache.isColorLayerInitialized(c));
        }

        const QRect tile0_rect = cache.sourceRectForTile(0);
        const QImage atlas_tile0 = cache.atlasImage().copy(tile0_rect).convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(atlas_tile0, doc_img);

        // Verify the two sub-chars inside Tile 0 actually rendered with DIFFERENT colors!
        QVERIFY(doc_img.pixel(0, 0) != doc_img.pixel(8, 0));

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
    QSignalSpy matSpy(&state, &State::charMaterialUpdated);
    state.setCharMaterial(5, 0x2DU); // masked to 0x0D (13)
    QCOMPARE(state.getCharMaterial(5), uint8_t { 13U });
    QVERIFY(state.hasNonDefaultCharMaterials());
    QCOMPARE(matSpy.count(), 1);
    state.undo();
    QCOMPARE(state.getCharMaterial(5), uint8_t { 0U });
    QVERIFY(state.charMaterials().empty());
    state.redo();
    QCOMPARE(state.getCharMaterial(5), uint8_t { 13U });

    // SetTileTagCommand + Undo/Redo.
    QSignalSpy tagSpy(&state, &State::tileTagUpdated);
    state.setTileTag(1, 0xABU);
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });
    QVERIFY(state.hasNonDefaultTileTags());
    QCOMPARE(tagSpy.count(), 1);
    state.undo();
    QCOMPARE(state.getTileTag(1), uint8_t { 0U });
    QVERIFY(state.tileTags().empty());
    state.redo();
    QCOMPARE(state.getTileTag(1), uint8_t { 0xABU });

    // SetTileNameCommand: 32-char truncation + printable ASCII sanitization + Undo/Redo.
    QSignalSpy nameSpy(&state, &State::tileNameUpdated);
    state.setTileName(1, QStringLiteral("  Wall\x01\n\t_123456789012345678901234567890  "));
    QCOMPARE(state.getTileName(1).size(), State::kMaxTileNameLength);
    QCOMPARE(state.getTileName(1), QStringLiteral("Wall_123456789012345678901234567"));
    QVERIFY(state.hasNonDefaultTileNames());
    QCOMPARE(nameSpy.count(), 1);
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
    State::ExportProperties ep1;
    State::ExportProperties ep2;
    QCOMPARE(ep1.addresses[6], uint16_t { 0x5400U });
    QCOMPARE(ep1.addresses[7], uint16_t { 0x5800U });
    QVERIFY(ep1 == ep2);
    ep2.addresses[6] = 0x5500U;
    QVERIFY(ep1 != ep2);
    ep2.addresses[6] = 0x5400U;
    ep2.addresses[7] = 0x5900U;
    QVERIFY(ep1 != ep2);
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/level.bin"), State::EXPORT_FEATURE_CHAR_MATERIALS),
        QStringLiteral("/tmp/level-materials.bin"));
    QCOMPARE(
        State::filenameFixSuffix(QStringLiteral("/tmp/level-materials.bin"), State::EXPORT_FEATURE_TILE_TAGS),
        QStringLiteral("/tmp/level-tile-tags.bin"));

    // ActiveDocumentRelay forwards charColorUpdated, charMaterialUpdated, tileTagUpdated, tileNameUpdated.
    ActiveDocumentRelay relay;
    relay.setActiveState(&state);
    QSignalSpy relayCharColor(&relay, &ActiveDocumentRelay::charColorUpdated);
    QSignalSpy relayCharMat(&relay, &ActiveDocumentRelay::charMaterialUpdated);
    QSignalSpy relayTileTag(&relay, &ActiveDocumentRelay::tileTagUpdated);
    QSignalSpy relayTileName(&relay, &ActiveDocumentRelay::tileNameUpdated);
    state.setColorForPenForChar(State::PEN_FOREGROUND, 7, 2);
    state.setCharMaterial(2, 4U);
    state.setTileTag(0, 77U);
    state.setTileName(0, QStringLiteral("Floor"));
    QCOMPARE(relayCharColor.count(), 1);
    QCOMPARE(relayCharMat.count(), 1);
    QCOMPARE(relayTileTag.count(), 1);
    QCOMPARE(relayTileName.count(), 1);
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

    // State-dispatched wrapper respects keyboard mapping.
    State state;
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
    QCOMPARE(utilsAsciiToScreenCode(&state, static_cast<quint8>('A')), utilsAsciiToCommodore8Bit(static_cast<quint8>('A')));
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
    QVERIFY(timer.elapsed() < 200);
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
    const QColor expected_fg = Palette::getColor(state.getGlobalColorForPen(State::PEN_FOREGROUND));
    QCOMPARE(cache.atlasImage().pixelColor(rect_tile2.x(), rect_tile2.y()), expected_fg);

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
            QFile f(fnt_path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(QByteArray(1024, '\x11')), static_cast<qint64>(1024));
        }
        const QString raw_path = temp_dir.filePath(QStringLiteral("c64.raw"));
        {
            QFile f(raw_path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(QByteArray(256, '\x22')), static_cast<qint64>(256));
        }
        const QString prg_path = temp_dir.filePath(QStringLiteral("c64.prg"));
        {
            QFile f(prg_path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QByteArray prg;
            prg.append('\x00');
            prg.append('\x38');
            prg.append(16, '\x33');
            QCOMPARE(f.write(prg), static_cast<qint64>(prg.size()));
        }

        State state;
        const auto res_fnt = state.openFile(fnt_path);
        QVERIFY2(res_fnt.isOk(), qPrintable(res_fnt.isOk() ? QString() : res_fnt.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x11U));

        // Loading a non-.fnt file into the same State must reset keyboard mapping to C64.
        const auto res_raw = state.openFile(raw_path);
        QVERIFY2(res_raw.isOk(), qPrintable(res_raw.isOk() ? QString() : res_raw.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x22U));

        const auto res_prg = state.openFile(prg_path);
        QVERIFY2(res_prg.isOk(), qPrintable(res_prg.isOk() ? QString() : res_prg.errorMessage()));
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x33U));

        State::ExportProperties ep = state.exportProperties();
        ep.format = static_cast<State::ExportFormat>(99);
        state.setExportedFilenameDirect(temp_dir.filePath(QStringLiteral("out.bin")));
        state.setExportPropertiesDirect(ep);
        const auto export_res = state.export_();
        QVERIFY(!export_res.isOk());
        QCOMPARE(export_res.error().code, vchar64::ErrorCode::InvalidExportFormat);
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

        QSignalSpy comp_spy(&state, &State::tileCompositionUpdated);
        const uint64_t rev_before_undo = state.tileTableRevision();
        state.undo();
        QCOMPARE(comp_spy.count(), 1);
        QCOMPARE(state.tileTableRevision(), rev_before_undo + 1ULL);
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), 3);

        comp_spy.clear();
        const uint64_t rev_before_redo = state.tileTableRevision();
        state.redo();
        QCOMPARE(comp_spy.count(), 1);
        QCOMPARE(state.tileTableRevision(), rev_before_redo + 1ULL);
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

    vchar64::SpriteBank bank;
    vchar64::HardwareSprite sprite;
    sprite.name = QStringLiteral("Hero");
    sprite.pixels[0] = 0xAAU;
    bank.sprites.push_back(sprite);
    state.setSpriteBankDirect(bank);

    QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 9U })));
    state.clearUndoStack();

    const State::CharsetBuffer original_charset = state.charset();
    const std::vector<uint8_t> expected_materials = state.charMaterials();
    const std::vector<uint8_t> expected_tags = state.tileTags();
    const std::vector<QString> expected_names = state.tileNames();
    const std::vector<vchar64::TerrainSet> expected_terrains = state.terrainSets();
    const vchar64::SpriteBank expected_sprites = state.spriteBank();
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
    QCOMPARE(state.spriteBank(), expected_sprites);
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

    QSignalSpy spy_idx(&state, &State::mapIndexUpdated);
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
    QCOMPARE(spy_idx.count(), 1);
    QCOMPARE(spy_size.count(), 1);
    QCOMPARE(spy_names.count(), 1);
    QVERIFY(spy_colors.count() >= 1);
    QCOMPARE(spy_content.count(), 1);

    // 3. Landmine #2: public State::setMapIndex syncs _mapSize & emits mapSizeUpdated + colorPropertiesUpdated.
    spy_idx.clear();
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
    const QImage img1 = DocumentImageRenderer::renderMap(state, 1, false);
    QCOMPARE(img1.size(), QSize(320, 200));

    state.setMapIndex(1);
    const QImage img0 = DocumentImageRenderer::renderMap(state, 0, false);
    QCOMPARE(img0.size(), QSize(320, 1600));
    QCOMPARE(
        QColor::fromRgba(img0.pixel(39 * 8, 199 * 8)),
        Palette::getColor(state.getColorForPen(State::PEN_FOREGROUND, 1)));
    QVERIFY(
        QColor::fromRgba(img0.pixel(39 * 8, 199 * 8))
        != Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)));

    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());
    const QString base_png = tmp_dir.filePath(QStringLiteral("het.png"));
    const auto png_res = state.exportPNG(base_png, false, true, false, true);
    QVERIFY2(png_res.isOk(), qPrintable(png_res.isOk() ? QString() : png_res.errorMessage()));

    const QImage exported_map1(tmp_dir.filePath(QStringLiteral("het-map01.png")));
    const QImage exported_map2(tmp_dir.filePath(QStringLiteral("het-map02.png")));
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
        QSignalSpy spy_tile_props(&state, &State::tilePropertiesUpdated);
        QSignalSpy spy_tile_comp(&state, &State::tileCompositionUpdated);
        QSignalSpy spy_map_size(&state, &State::mapSizeUpdated);
        QSignalSpy spy_map_content(&state, &State::mapContentUpdated);

        const uint64_t rev_before = state.tileTableRevision();
        const State::TileProperties valid_arb {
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
        QVERIFY(state.setTileTableDirect(valid_arb, valid_table));
        QCOMPARE(state.getTileProperties(), valid_arb);
        QCOMPARE(state.tileTable(), valid_table);
        QCOMPARE(state.tileTableRevision(), rev_before + 1ULL);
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
        QCOMPARE(spy_tile_props.count(), 0);
        QCOMPARE(spy_tile_comp.count(), 0);
        QCOMPARE(spy_map_size.count(), 0);
        QCOMPARE(spy_map_content.count(), 0);

        // Atomic failures: zero mutation and unchanged revision.
        const State::TileProperties saved_props = state.getTileProperties();
        const std::vector<uint16_t> saved_table = state.tileTable();
        const State::TileColorsBuffer saved_colors = state.tileColors();
        const State::TileScreenColorsBuffer saved_screen_colors = state.tileScreenColors();
        const uint64_t saved_rev = state.tileTableRevision();

        auto assert_invalid_table = [&](const State::TileProperties& bad_props, const std::vector<uint16_t>& bad_table) {
            QVERIFY(!state.setTileTableDirect(bad_props, bad_table));
            QCOMPARE(state.getTileProperties(), saved_props);
            QCOMPARE(state.tileTable(), saved_table);
            QCOMPARE(state.tileColors(), saved_colors);
            QCOMPARE(state.tileScreenColors(), saved_screen_colors);
            QCOMPARE(state.tileTableRevision(), saved_rev);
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
        assert_invalid_table(valid_arb, std::vector<uint16_t>(15U, 0U));
        assert_invalid_table(valid_arb, std::vector<uint16_t>(17U, 0U));
        // Entry >= activeCharCount() (256 in Text mode).
        std::vector<uint16_t> oob_table = valid_table;
        oob_table[7] = 256U;
        assert_invalid_table(valid_arb, oob_table);

        // Formulaic layout unconditionally clears passed non-empty tileTable and increments revision.
        const State::TileProperties formula_props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(state.setTileTableDirect(formula_props, std::vector<uint16_t> { 1U, 2U, 3U }));
        QCOMPARE(state.getTileProperties(), formula_props);
        QVERIFY(state.tileTable().empty());
        QCOMPARE(state.tileTableRevision(), saved_rev + 1ULL);
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(spy_contents.count(), 0);
        QCOMPARE(spy_tile_props.count(), 0);
    }

    // Bitmap ceiling in setTileTableDirect: 4096 valid, 4097 invalid, entry >= activeCharCount() invalid.
    {
        State bmp_state;
        QVERIFY(bmp_state.assignImportedBuffers(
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
        bmp_state.clearUndoStack();

        const State::TileProperties max_bmp_props {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            State::kMaxBitmapTiles
        };
        std::vector<uint16_t> max_bmp_table(static_cast<size_t>(State::kMaxBitmapTiles), 999U);
        QVERIFY(bmp_state.setTileTableDirect(max_bmp_props, max_bmp_table));
        QCOMPARE(bmp_state.maxTiles(), State::kMaxBitmapTiles);

        // Entry 1000 == activeCharCount() (1000) must fail atomically.
        std::vector<uint16_t> bad_bmp_entry = max_bmp_table;
        bad_bmp_entry[0] = 1000U;
        QVERIFY(!bmp_state.setTileTableDirect(max_bmp_props, bad_bmp_entry));

        // 4097 tiles exceeds kMaxBitmapTiles (4096) and must fail.
        const State::TileProperties over_bmp_props {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            State::kMaxBitmapTiles + 1
        };
        QVERIFY(!bmp_state.setTileTableDirect(
            over_bmp_props,
            std::vector<uint16_t>(static_cast<size_t>(State::kMaxBitmapTiles + 1), 0U)));
        QCOMPARE(bmp_state.undoStack()->count(), 0);
    }

    // B. State::replaceActiveMapDirect()
    {
        State state;
        // Build 2 heterogeneous maps: map 0 (20x15) and map 1 (24x18).
        std::vector<QSize> init_sizes { QSize(20, 15), QSize(24, 18) };
        std::vector<State::MapBuffer> init_maps {
            State::MapBuffer(20U * 15U, 3U),
            State::MapBuffer(24U * 18U, 7U)
        };
        std::vector<State::ColorMapBuffer> init_colors {
            State::ColorMapBuffer(20U * 15U, 0x04U),
            State::ColorMapBuffer(24U * 18U, 0x06U)
        };
        QVERIFY(state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            init_sizes,
            init_maps,
            init_colors,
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
        QCOMPARE(state.mapAt(0), init_maps[0]);
        QCOMPARE(state.colorMapAt(0), init_colors[0]);
        QCOMPARE(state.getMapSize(1), QSize(10, 10));
        QCOMPARE(state.getMapSize(), QSize(10, 10));
        QCOMPARE(state.mapAt(1)[0], static_cast<uint16_t>(42U));
        QCOMPARE(state.colorMapAt(1)[0], static_cast<uint8_t>(0x05U));
        QCOMPARE(state.colorMapAt(1)[99], static_cast<uint8_t>(0x0FU));
        QVERIFY(state.screenColorMaps().empty());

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
        State bmp_state;
        QVERIFY(bmp_state.assignImportedBuffers(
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
        bmp_state.clearUndoStack();

        State::ScreenColorMapBuffer custom_screen(200U, 0x7AU);
        QVERIFY(bmp_state.replaceActiveMapDirect(
            QSize(20, 10),
            State::MapBuffer(200U, 1U),
            State::ColorMapBuffer(200U, 0x03U),
            custom_screen));
        QCOMPARE(bmp_state.getMapSize(), QSize(20, 10));
        QCOMPARE(bmp_state.screenColorMaps().size(), static_cast<size_t>(1U));
        QCOMPARE(bmp_state.screenColorMaps()[0][0], static_cast<uint8_t>(0x7AU));

        // Empty screenColorCells defaults to kDefaultScreenColor.
        QVERIFY(bmp_state.replaceActiveMapDirect(
            QSize(10, 5),
            State::MapBuffer(50U, 2U),
            State::ColorMapBuffer(50U, 0x04U)));
        QCOMPARE(bmp_state.screenColorMaps()[0].size(), static_cast<size_t>(50U));
        QCOMPARE(bmp_state.screenColorMaps()[0][0], State::kDefaultScreenColor);
        QCOMPARE(bmp_state.undoStack()->count(), 0);
    }

    // Total map cells cap (canResizeActiveMapTo == false) rejects atomically.
    {
        State near_cap_state;
        const size_t full_4096_cells = 4096U * 4096U;
        const size_t almost_4096_cells = 4096U * 4095U;
        std::vector<QSize> var_sizes {
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4095),
            QSize(40, 25),
        };
        std::vector<State::MapBuffer> var_maps;
        var_maps.reserve(5U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(almost_4096_cells, 0U);
        var_maps.emplace_back(1000U, 0U);
        QVERIFY(near_cap_state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            std::move(var_sizes),
            std::move(var_maps),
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

QTEST_GUILESS_MAIN(TestStateAndCommands)
#include "tst_state_and_commands.moc"
