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

// Headless `QTest` suite verifying `vchar64::planAssetOptimization`,
// `vchar64::materializeArbitraryTileTable`, `State::optimizeAssets`, and
// `OptimizeAssetsCommand` across VIC-II Hi-Res, Multicolor, and Extended Color
// modes, Formulaic/Arbitrary conversions, Golden CTM v5 compression, sorting
// invariants, and signal ordering.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QObject>
#include <QPoint>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QtTest>

#include "commands.h"
#include "core/animation.h"
#include "core/assetoptimizer.h"
#include "core/documentimagerenderer.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::SourcePath;

// Returns a deterministic non-zero `8x8` glyph pattern seeded by `seed`.
[[nodiscard]] State::CharGlyph MakeGlyph(uint8_t seed) noexcept
{
    State::CharGlyph glyph { };
    for (size_t row = 0U; row < 8U; ++row) {
        uint8_t value = static_cast<uint8_t>(
            (static_cast<unsigned int>(seed) * 37U + static_cast<unsigned int>(row) * 13U + 1U) & 0xFFU);
        if (value == 0U) {
            value = static_cast<uint8_t>((row + 1U) * 17U);
        }
        glyph[row] = value;
    }
    return glyph;
}

// Returns an `8x8` glyph with every row filled to `byte_value`.
[[nodiscard]] State::CharGlyph MakeSolidGlyph(uint8_t byte_value) noexcept
{
    State::CharGlyph glyph { };
    glyph.fill(byte_value);
    return glyph;
}

// Writes `glyph` into `charset` at `physical_slot`.
void WriteGlyph(State::CharsetBuffer& charset, int physical_slot, const State::CharGlyph& glyph) noexcept
{
    const size_t byte_offset = static_cast<size_t>(physical_slot) * 8U;
    std::copy_n(glyph.data(), 8U, charset.data() + byte_offset);
}

// Reads and returns the `8x8` glyph at `physical_slot` from `charset`.
[[nodiscard]] State::CharGlyph ReadGlyph(const State::CharsetBuffer& charset, int physical_slot) noexcept
{
    State::CharGlyph glyph { };
    const size_t byte_offset = static_cast<size_t>(physical_slot) * 8U;
    std::copy_n(charset.data() + byte_offset, 8U, glyph.data());
    return glyph;
}

struct MapRenderSnapshot {
    std::vector<QImage> opaque;
    std::vector<QImage> transparent;
};

// Renders opaque and transparent snapshots for every map plane in `state`.
[[nodiscard]] MapRenderSnapshot SnapshotMaps(const State& state)
{
    MapRenderSnapshot snapshot;
    const int map_count = state.getMapCount();
    snapshot.opaque.reserve(static_cast<size_t>(map_count));
    snapshot.transparent.reserve(static_cast<size_t>(map_count));
    for (int map_index = 0; map_index < map_count; ++map_index) {
        snapshot.opaque.push_back(DocumentImageRenderer::renderMap(state, map_index, false));
        snapshot.transparent.push_back(DocumentImageRenderer::renderMap(state, map_index, true));
    }
    return snapshot;
}

// Verifies opaque and transparent `DocumentImageRenderer::renderMap` outputs match
// `expected` across every map plane in `actual`.
void AssertMapPixelsEqual(const State& actual, const MapRenderSnapshot& expected)
{
    QCOMPARE(actual.getMapCount(), static_cast<int>(expected.opaque.size()));
    for (int map_index = 0; map_index < actual.getMapCount(); ++map_index) {
        const size_t plane_index = static_cast<size_t>(map_index);
        QCOMPARE(DocumentImageRenderer::renderMap(actual, map_index, false), expected.opaque[plane_index]);
        QCOMPARE(DocumentImageRenderer::renderMap(actual, map_index, true), expected.transparent[plane_index]);
    }
}

} // namespace

class TestAssetOptimizer : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testPixelEquivalenceMatrixMultiMap_data();
    void testPixelEquivalenceMatrixMultiMap();
    void testMulticolorBit3SplitAndDormantTileColors();
    void testExtendedColorModeBanksAndFormulaAutoConvert();
    void testFormulaicInterleavedVsDisjointConversions();
    void testFormula1x1NonEcmRemoveUnusedChars();
    void testFormula1x1PerTileCharDedupColorConflict();
    void testStatsReconciliationBlankPaddingAndKeepIndexZero();
    void testGoldenArmalyteCtmV5Compression();
    void testTileSortModesLuminancePaletteAndInvariants();
    void testNoOpUndoStackAndSignalOrdering();
    void testBitmapModesOptimizationScreenColorsAnd16BitTileTable();
    void testPerCharDefAndMetadataPreservationAndConflictGuards();
    void testFormulaicNoOpDoesNotConvertToArbitrary();
    void testAnimationPreservationRemapAndTerrainSetUndo();
    void testFormulaSheet1x1RemoveUnusedAndDuplicateChars();
    void testDuplicateTilesAndCharsGuardTileAnimationsAndCharCycles();
    void testPonytailAuditTerrainMaskPreservation();
    void testMultiBankOptimizationActiveOnlyAndAllBanksIsolation();
    void testWave1MultiBankFormulaicToArbitraryAndAllBanksUnchanged();
    void testMultiBankOptimizationPreservesUpperBankFontKerning();
    void testAuditWave6MultiBankFastPathMixedRoomOverridesAndNonOverrides();
    void testPonytailAuditMultiBankEqualSizePreservesInactiveBankKerning();
    void testPerBankHeterogeneousOptimizeSingleAndAllBanksUndo();
    void testFormulaicToArbitraryActiveCharAccounting();
    void testTileNameDistinctnessPreservedInStage2AndStage4();

private:
    int _savedPalette = Palette::PEPTO;
};

void TestAssetOptimizer::initTestCase()
{
    _savedPalette = Palette::activePalette();
    Palette::setActivePalette(Palette::PEPTO);
}

void TestAssetOptimizer::cleanupTestCase()
{
    Palette::setActivePalette(_savedPalette);
}

void TestAssetOptimizer::testPixelEquivalenceMatrixMultiMap_data()
{
    QTest::addColumn<int>("char_mode");
    QTest::addColumn<int>("foreground_mode");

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

    for (const auto& [char_mode_name, char_mode_value] : kCharModes) {
        for (const auto& [foreground_mode_name, foreground_mode_value] : kForegroundModes) {
            const QByteArray name = QByteArray(char_mode_name) + "_" + QByteArray(foreground_mode_name);
            QTest::newRow(name.constData()) << char_mode_value << foreground_mode_value;
        }
    }
}

void TestAssetOptimizer::testPixelEquivalenceMatrixMultiMap()
{
    QFETCH(int, char_mode);
    QFETCH(int, foreground_mode);

    State state;
    state.setCharacterModeDirect(static_cast<State::CharacterMode>(char_mode));
    state.setForegroundColorModeDirect(static_cast<State::ForegroundColorMode>(foreground_mode));
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 5U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 10U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);

    State::TileProperties tile_properties;
    tile_properties.size = QSize(2, 2);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_properties.tileCount = 8;

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    const bool is_extended_color = (char_mode == static_cast<int>(State::CHARACTER_MODE_EXTENDED_COLOR));

    // Glyphs 1..6: 3 duplicate pairs + unique glyphs + unused WIP glyphs 10..15.
    WriteGlyph(charset, 1, MakeGlyph(10U));
    WriteGlyph(charset, 2, MakeGlyph(20U));
    WriteGlyph(charset, 3, MakeGlyph(10U)); // duplicate of 1
    WriteGlyph(charset, 4, MakeGlyph(30U));
    WriteGlyph(charset, 5, MakeGlyph(20U)); // duplicate of 2
    WriteGlyph(charset, 6, MakeGlyph(40U));
    for (int slot = 10; slot <= 15; ++slot) {
        WriteGlyph(charset, slot, MakeGlyph(static_cast<uint8_t>(100 + slot)));
    }

    // Build 8 2x2 tiles:
    // - Tile 0: blank [0,0,0,0]
    // - Tile 1: [1,2,4,6]
    // - Tile 2: duplicate of Tile 1 via duplicate glyphs [3,5,4,6] (or ECM bank bits)
    // - Tile 3: unique [4,6,1,2]
    // - Tiles 4..7: unused in maps
    const uint8_t bank1_mask = is_extended_color ? uint8_t { 0x40U } : uint8_t { 0U };
    const uint8_t bank2_mask = is_extended_color ? uint8_t { 0x80U } : uint8_t { 0U };
    std::vector<uint16_t> tile_table = {
        0U,
        0U,
        0U,
        0U,
        1U,
        static_cast<uint8_t>(2U | bank1_mask),
        4U,
        static_cast<uint8_t>(6U | bank2_mask),
        3U,
        static_cast<uint8_t>(5U | bank1_mask),
        4U,
        static_cast<uint8_t>(6U | bank2_mask),
        4U,
        6U,
        1U,
        2U,
        10U,
        11U,
        12U,
        13U,
        14U,
        15U,
        10U,
        11U,
        1U,
        1U,
        1U,
        1U,
        2U,
        2U,
        2U,
        2U,
    };

    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
    tile_colors[0] = 1U;
    tile_colors[1] = 10U;
    tile_colors[2] = 10U; // matches Tile 1
    tile_colors[3] = 2U;

    const QSize map_size(4, 3);
    std::vector<State::MapBuffer> maps = {
        { 0U, 1U, 2U, 3U, 1U, 2U, 0U, 3U, 3U, 2U, 1U, 0U },
        { 2U, 3U, 1U, 0U, 0U, 1U, 2U, 3U, 2U, 2U, 1U, 1U },
        { 3U, 0U, 2U, 1U, 3U, 3U, 0U, 0U, 1U, 2U, 3U, 0U },
    };
    std::vector<State::ColorMapBuffer> color_maps = {
        { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U },
        { 12U, 11U, 10U, 9U, 8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U },
        { 2U, 4U, 6U, 8U, 10U, 12U, 14U, 0U, 1U, 3U, 5U, 7U },
    };

    QVERIFY(state.assignImportedBuffers(
        charset,
        tile_colors,
        map_size,
        maps,
        color_maps,
        tile_properties,
        tile_table));
    state.clearUndoStack();

    const MapRenderSnapshot before_images = SnapshotMaps(state);
    const State::CharsetBuffer before_charset = state.charset();
    const State::TileColorsBuffer before_tile_colors = state.tileColors();
    const State::TileProperties before_tile_properties = state.tileProperties();
    const std::vector<uint16_t> before_tile_table = state.tileTable();
    const std::vector<State::MapBuffer> before_maps = state.maps();
    const std::vector<State::ColorMapBuffer> before_color_maps = state.colorMaps();

    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = true;
    options.removeDuplicateTiles = true;
    options.removeUnusedChars = true;
    options.removeDuplicateChars = true;
    options.keepIndexZero = true;

    const vchar64::AssetOptimizationPlan plan = vchar64::planAssetOptimization(state, options);
    const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

    QCOMPARE(stats.changed, plan.stats.changed);
    QCOMPARE(stats.tilesBefore, 8);
    QVERIFY(stats.changed);
    QVERIFY(stats.tilesAfter < stats.tilesBefore);
    QVERIFY(stats.activeCharsAfter < stats.activeCharsBefore);
    QCOMPARE(
        stats.activeCharsBefore - stats.activeCharsAfter,
        stats.unusedCharsRemoved + stats.duplicateCharsRemoved);

    AssertMapPixelsEqual(state, before_images);
    QCOMPARE(state.colorMaps(), before_color_maps);

    const State::CharsetBuffer after_charset = state.charset();
    const State::TileColorsBuffer after_tile_colors = state.tileColors();
    const State::TileProperties after_tile_properties = state.tileProperties();
    const std::vector<uint16_t> after_tile_table = state.tileTable();
    const std::vector<State::MapBuffer> after_maps = state.maps();

    state.undo();
    QCOMPARE(state.charset(), before_charset);
    QCOMPARE(state.tileColors(), before_tile_colors);
    QCOMPARE(state.tileProperties(), before_tile_properties);
    QCOMPARE(state.tileTable(), before_tile_table);
    QCOMPARE(state.maps(), before_maps);
    QCOMPARE(state.colorMaps(), before_color_maps);
    AssertMapPixelsEqual(state, before_images);

    state.redo();
    QCOMPARE(state.charset(), after_charset);
    QCOMPARE(state.tileColors(), after_tile_colors);
    QCOMPARE(state.tileProperties(), after_tile_properties);
    QCOMPARE(state.tileTable(), after_tile_table);
    QCOMPARE(state.maps(), after_maps);
    QCOMPARE(state.colorMaps(), before_color_maps);
    AssertMapPixelsEqual(state, before_images);
}

void TestAssetOptimizer::testMulticolorBit3SplitAndDormantTileColors()
{
    // Sub-case A: Multicolor + PER_TILE distinguishes 0x02 (Hi-Res) vs 0x0A (MC).
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        tile_properties.tileCount = 4;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph glyph_a = MakeGlyph(15U);
        WriteGlyph(charset, 1, glyph_a);
        WriteGlyph(charset, 2, glyph_a);
        WriteGlyph(charset, 3, glyph_a);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[0] = 1U;
        tile_colors[1] = 0x02U; // Red 1bpp Hi-Res
        tile_colors[2] = 0x0AU; // Red 2bpp MC
        tile_colors[3] = 0x0AU; // Duplicate of Tile 2

        const std::vector<uint16_t> tile_table = { 0U, 1U, 2U, 3U };
        const std::vector<State::MapBuffer> maps = { { 0U, 1U, 2U, 3U } };

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            maps,
            { },
            tile_properties,
            tile_table));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QCOMPARE(stats.duplicateTilesRemoved, 1);
        QCOMPARE(stats.tilesAfter, 3);
        QCOMPARE(state.tileColors()[1], uint8_t { 0x02U });
        QCOMPARE(state.tileColors()[2], uint8_t { 0x0AU });
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case B: PER_CHAR and GLOBAL ignore dormant _tileColors differences.
    static constexpr std::array<State::ForegroundColorMode, 2> kDormantModes = {
        State::FOREGROUND_COLOR_PER_CHAR,
        State::FOREGROUND_COLOR_GLOBAL,
    };
    for (const State::ForegroundColorMode foreground_mode : kDormantModes) {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(foreground_mode);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        tile_properties.tileCount = 3;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph glyph_a = MakeGlyph(25U);
        WriteGlyph(charset, 1, glyph_a);
        WriteGlyph(charset, 2, glyph_a);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 0x02U;
        tile_colors[2] = 0x0AU;

        const std::vector<uint16_t> tile_table = { 0U, 1U, 2U };
        const std::vector<State::MapBuffer> maps = { { 0U, 1U, 2U } };
        const std::vector<State::ColorMapBuffer> color_maps = { { 1U, 2U, 10U } };

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(3, 1),
            maps,
            color_maps,
            tile_properties,
            tile_table));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QCOMPARE(stats.duplicateTilesRemoved, 1);
        QCOMPARE(stats.tilesAfter, 2);
        QCOMPARE(state.colorMaps(), color_maps);
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testExtendedColorModeBanksAndFormulaAutoConvert()
{
    // Sub-case A: 1x1 Formulaic ECM -> auto-converts to Arbitrary, preserves 0xC0 banks,
    // packs 0..63 pool, and preserves split-screen bytes 512..2047.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph glyph_two = MakeGlyph(11U);
        const State::CharGlyph glyph_seven = MakeGlyph(77U);
        WriteGlyph(charset, 2, glyph_two);
        WriteGlyph(charset, 5, glyph_two); // duplicate of physical 2
        WriteGlyph(charset, 7, glyph_seven);

        // Place split-screen sentinel bytes in slots 64..255 (bytes 512..2047).
        for (int slot = 64; slot < 256; ++slot) {
            WriteGlyph(charset, slot, MakeSolidGlyph(static_cast<uint8_t>((slot ^ 0xA5) & 0xFF)));
        }
        const State::CharsetBuffer original_charset = charset;

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[0x02] = 1U;
        tile_colors[0x42] = 3U;
        tile_colors[0x85] = 4U;
        tile_colors[0xC7] = 7U;

        const std::vector<State::MapBuffer> maps = { { 0x02U, 0x42U, 0x85U, 0xC7U } };
        QVERIFY(state.assignImportedBuffers(charset, tile_colors, QSize(4, 1), maps, { }, tile_properties, { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeDuplicateTiles = true;
        options.removeUnusedChars = true;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().interleaved, 1);
        QCOMPARE(stats.tilesAfter, 5); // pinned 0 + {0x02, 0x42, 0x85, 0xC7}
        QCOMPARE(stats.activeCharsAfter, 3); // 0 + glyph_two + glyph_seven

        // Verify bank bits preserved on every mapped tile's character entry.
        const std::vector<uint16_t>& new_map = state.mapAt(0);
        const int char0 = state.getTileCharIndex(static_cast<int>(new_map[0]), 0, 0);
        const int char1 = state.getTileCharIndex(static_cast<int>(new_map[1]), 0, 0);
        const int char2 = state.getTileCharIndex(static_cast<int>(new_map[2]), 0, 0);
        const int char3 = state.getTileCharIndex(static_cast<int>(new_map[3]), 0, 0);
        QCOMPARE(char0 & 0xC0, 0x00);
        QCOMPARE(char1 & 0xC0, 0x40);
        QCOMPARE(char2 & 0xC0, 0x80);
        QCOMPARE(char3 & 0xC0, 0xC0);
        QCOMPARE(char0 & 0x3F, char1 & 0x3F);
        QCOMPARE(char0 & 0x3F, char2 & 0x3F);
        QVERIFY((char3 & 0x3F) < State::ECM_CHAR_COUNT);

        // Verify split-screen bytes 512..2047 untouched.
        for (size_t byte_index = State::ECM_CHAR_BUFFER_SIZE; byte_index < State::CHAR_BUFFER_SIZE; ++byte_index) {
            QCOMPARE(state.charset()[byte_index], original_charset[byte_index]);
        }

        AssertMapPixelsEqual(state, before_images);

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        AssertMapPixelsEqual(state, before_images);

        state.redo();
        QVERIFY(state.isArbitraryTileLayout());
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case B: 2x2 Formulaic ECM with pure sort also converts to Arbitrary cleanly.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (int physical_slot = 1; physical_slot < 16; ++physical_slot) {
            WriteGlyph(charset, physical_slot, MakeGlyph(static_cast<uint8_t>(physical_slot * 3)));
        }
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 10U;
        tile_colors[2] = 2U;

        const std::vector<State::MapBuffer> maps = { { 1U, 2U, 2U, 2U } };
        QVERIFY(state.assignImportedBuffers(charset, tile_colors, QSize(4, 1), maps, { }, tile_properties, { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions sort_options;
        sort_options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(sort_options);

        QVERIFY(stats.changed);
        QVERIFY(stats.tilesReordered);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().interleaved, 1);
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testFormulaicInterleavedVsDisjointConversions()
{
    // Sub-case A: Overlapping interleaved (2x2, interleaved = 2, maxTiles = 64).
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 2;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (int slot = 0; slot < 20; ++slot) {
            WriteGlyph(charset, slot, MakeGlyph(static_cast<uint8_t>(slot + 1)));
        }
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 7U;
        tile_colors[2] = 2U;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            { { 0U, 1U, 2U, 1U } },
            { },
            tile_properties,
            { }));
        QCOMPARE(state.getTileCharIndex(0, 1, 0), 2);
        QCOMPARE(state.getTileCharIndex(1, 0, 0), 1);

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions sort_options;
        sort_options.tileSortMode = vchar64::TileSortMode::kColorIndex;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(sort_options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        AssertMapPixelsEqual(state, before_images);

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().interleaved, 2);
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case B: Disjoint 2x2 Formulaic (interleaved = 1 and interleaved = 64) stays Formulaic
    // under pure TileSortMode::kColorIndex.
    static constexpr std::array<int, 2> kDisjointInterleaves = { 1, 64 };
    for (const int interleave : kDisjointInterleaves) {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = interleave;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (int slot = 0; slot < 256; ++slot) {
            WriteGlyph(charset, slot, MakeGlyph(static_cast<uint8_t>(slot)));
        }

        State::TileColorsBuffer tile_colors(static_cast<size_t>(State::kMaxArbitraryTiles), uint8_t { 12U });
        tile_colors[0] = 15U; // pinned
        tile_colors[1] = 6U;
        tile_colors[2] = 2U;
        tile_colors[3] = 4U;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            { { 0U, 1U, 2U, 3U } },
            { },
            tile_properties,
            { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions sort_options;
        sort_options.tileSortMode = vchar64::TileSortMode::kColorIndex;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(sort_options);

        QVERIFY(stats.changed);
        QVERIFY(!stats.convertedToArbitrary);
        QVERIFY(stats.tilesReordered);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().interleaved, interleave);
        QCOMPARE(state.tileColors()[0], uint8_t { 15U });
        QCOMPARE(state.tileColors()[1], uint8_t { 2U });
        QCOMPARE(state.tileColors()[2], uint8_t { 4U });
        QCOMPARE(state.tileColors()[3], uint8_t { 6U });
        AssertMapPixelsEqual(state, before_images);

        state.undo();
        AssertMapPixelsEqual(state, before_images);
        state.redo();
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case C: Disjoint 2x2 Formulaic (interleaved = 1):
    // - removeUnusedTiles removing >= 1 tile converts to Arbitrary with tileCount == tilesAfter.
    // - removeDuplicateChars alone converts 2x2 Formula -> Arbitrary.
    {
        State state;
        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 4, MakeGlyph(5U));
        WriteGlyph(charset, 8, MakeGlyph(5U));

        QVERIFY(state.assignImportedBuffers(
            charset,
            state.tileColors(),
            QSize(3, 1),
            { { 0U, 1U, 2U } },
            { },
            tile_properties,
            { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions prune_options;
        prune_options.removeUnusedTiles = true;
        const vchar64::AssetOptimizationStats prune_stats = state.optimizeAssets(prune_options);
        QVERIFY(prune_stats.convertedToArbitrary);
        QCOMPARE(prune_stats.tilesAfter, 3);
        QCOMPARE(state.maxTiles(), 3);
        AssertMapPixelsEqual(state, before_images);

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);

        vchar64::AssetOptimizationOptions dedup_char_options;
        dedup_char_options.removeDuplicateChars = true;
        const vchar64::AssetOptimizationStats dedup_char_stats = state.optimizeAssets(dedup_char_options);
        QVERIFY(dedup_char_stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case D: Overflowing 2x2 Formulaic (interleaved = 65, maxTiles = 64) auto-converts to
    // Arbitrary under pure TileSortMode::kColorIndex so Tile 60 (char 255 non-zero) swapping
    // with Tile 61 (char -1) preserves all rendered pixels across optimize/undo/redo.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 65;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (int tile_index = 0; tile_index < 64; ++tile_index) {
            for (int cell = 0; cell < 4; ++cell) {
                const int char_index = tile_index + cell * 65;
                if (char_index >= 0 && char_index < 256) {
                    WriteGlyph(charset, char_index, MakeGlyph(static_cast<uint8_t>(char_index)));
                }
            }
        }
        // Verify pre-conditions: slot 0 and slot 255 are non-zero, while unreferenced slot 64 is blank.
        QVERIFY(charset[0] != 0U || charset[1] != 0U);
        QCOMPARE(charset[static_cast<size_t>(64) * 8U], uint8_t { 0U });

        State::TileColorsBuffer tile_colors(static_cast<size_t>(State::kMaxArbitraryTiles), uint8_t { 1U });
        tile_colors[0] = 15U; // pinned
        tile_colors[60] = 9U;
        tile_colors[61] = 2U;
        tile_colors[62] = 12U;
        tile_colors[63] = 13U;

        State::MapBuffer map(4U, 60U);
        map[0] = 0U;
        map[1] = 60U;
        map[2] = 61U;
        map[3] = 62U;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            { map },
            { },
            tile_properties,
            { }));
        QCOMPARE(state.getTileCharIndex(60, 1, 1), 255);
        QCOMPARE(state.getTileCharIndex(61, 1, 1), -1);

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions sort_options;
        sort_options.tileSortMode = vchar64::TileSortMode::kColorIndex;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(sort_options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(stats.tilesReordered);
        QVERIFY(state.isArbitraryTileLayout());
        AssertMapPixelsEqual(state, before_images);

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().interleaved, 65);
        AssertMapPixelsEqual(state, before_images);

        state.redo();
        QVERIFY(state.isArbitraryTileLayout());
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testFormula1x1NonEcmRemoveUnusedChars()
{
    for (const bool keep_zero : { true, false }) {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph glyph_used_two = MakeGlyph(20U);
        const State::CharGlyph glyph_used_four = MakeGlyph(40U);
        WriteGlyph(charset, 1, MakeGlyph(10U)); // unused non-zero
        WriteGlyph(charset, 2, glyph_used_two); // used on maps
        WriteGlyph(charset, 3, MakeGlyph(30U)); // unused non-zero
        WriteGlyph(charset, 4, glyph_used_four); // used on maps

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[0] = 0x01U;
        tile_colors[1] = 0x05U;
        tile_colors[2] = 0x09U;
        tile_colors[3] = 0x06U;
        tile_colors[4] = 0x0CU;

        const std::vector<State::MapBuffer> maps = {
            { 2U, 4U, 2U, 4U },
            { 4U, 2U, 2U, 4U },
        };

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 1),
            maps,
            { },
            tile_properties,
            { }));
        state.clearUndoStack();

        const MapRenderSnapshot before_images = SnapshotMaps(state);
        const State::CharsetBuffer before_charset = state.charset();
        const State::TileColorsBuffer before_colors = state.tileColors();
        const std::vector<State::MapBuffer> before_maps = state.maps();

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedChars = true;
        options.keepIndexZero = keep_zero;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(!stats.convertedToArbitrary);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(stats.unusedCharsRemoved, 2);
        QCOMPARE(stats.activeCharsBefore - stats.activeCharsAfter, stats.unusedCharsRemoved);

        if (keep_zero) {
            QCOMPARE(stats.activeCharsBefore, 5);
            QCOMPARE(stats.activeCharsAfter, 3);
            QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[2], uint8_t { 0x0CU });
            QCOMPARE(state.tileColors()[3], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.tileColors()[4], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 1U, 2U, 1U, 2U }));
            QCOMPARE(state.mapAt(1), (State::MapBuffer { 2U, 1U, 1U, 2U }));
        } else {
            QCOMPARE(stats.activeCharsBefore, 4);
            QCOMPARE(stats.activeCharsAfter, 2);
            QCOMPARE(state.tileColors()[0], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[1], uint8_t { 0x0CU });
            QCOMPARE(state.tileColors()[2], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.tileColors()[3], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.tileColors()[4], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 0U, 1U, 0U, 1U }));
            QCOMPARE(state.mapAt(1), (State::MapBuffer { 1U, 0U, 0U, 1U }));
        }
        AssertMapPixelsEqual(state, before_images);

        const State::CharsetBuffer after_charset = state.charset();
        const State::TileColorsBuffer after_colors = state.tileColors();
        const std::vector<State::MapBuffer> after_maps = state.maps();

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.charset(), before_charset);
        QCOMPARE(state.tileColors(), before_colors);
        QCOMPARE(state.maps(), before_maps);
        AssertMapPixelsEqual(state, before_images);

        state.redo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.charset(), after_charset);
        QCOMPARE(state.tileColors(), after_colors);
        QCOMPARE(state.maps(), after_maps);
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testFormula1x1PerTileCharDedupColorConflict()
{
    // Conflicting colors case: 1x1 Formula, MC + PER_TILE, chars 1 & 2 identical with different colors.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(42U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x0BU;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(3, 1),
            { { 0U, 1U, 2U } },
            { },
            tile_properties,
            { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 256);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(stats.activeCharsBefore - stats.activeCharsAfter, 1);
        QCOMPARE(state.getTileCharIndex(1, 0, 0), state.getTileCharIndex(2, 0, 0));
        QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
        QCOMPARE(state.tileColors()[2], uint8_t { 0x0BU });
        AssertMapPixelsEqual(state, before_images);
    }

    // Non-blank slot 0 (`@`) with conflicting colors: unplaced blank tiles MUST map to a blank
    // fallback glyph slot rather than aliasing non-blank slot 0.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 0, MakeGlyph(99U)); // Non-blank C64 '@' at slot 0.
        const State::CharGlyph shared_glyph = MakeGlyph(42U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[0] = 0x08U;
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x0BU;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(3, 1),
            { { 0U, 1U, 2U } },
            { },
            tile_properties,
            { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.getTileCharIndex(1, 0, 0), state.getTileCharIndex(2, 0, 0));
        QVERIFY(state.getTileCharIndex(50, 0, 0) != state.getTileCharIndex(0, 0, 0));
        const int blank_tile_char = state.getTileCharIndex(50, 0, 0);
        const uint8_t* const blank_bytes = state.getCharAtIndex(blank_tile_char);
        QVERIFY(blank_bytes != nullptr);
        for (int row = 0; row < 8; ++row) {
            QCOMPARE(blank_bytes[row], uint8_t { 0U });
        }
        AssertMapPixelsEqual(state, before_images);
    }

    // Matching colors control case: stays TILE_LAYOUT_FORMULA.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(42U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x09U;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(3, 1),
            { { 0U, 1U, 2U } },
            { },
            tile_properties,
            { }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(!stats.convertedToArbitrary);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(stats.activeCharsBefore - stats.activeCharsAfter, 1);
        AssertMapPixelsEqual(state, before_images);
    }

    // Unplaced Tile 0 with keepIndexZero = true: Tile 0 stays mapped to blank slot 0
    // and activeCharsBefore - activeCharsAfter == unusedCharsRemoved + duplicateCharsRemoved.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(42U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x0BU;

        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(2, 1),
            { { 1U, 2U } },
            { },
            tile_properties,
            { }));
        state.clearUndoStack();

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(
            stats.activeCharsBefore - stats.activeCharsAfter,
            stats.unusedCharsRemoved + stats.duplicateCharsRemoved);
        QCOMPARE(state.tileTable()[0], uint16_t { 0U });
        QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
        QCOMPARE(state.getTileCharIndex(1, 0, 0), state.getTileCharIndex(2, 0, 0));
        QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
        QCOMPARE(state.tileColors()[2], uint8_t { 0x0BU });
        AssertMapPixelsEqual(state, before_images);

        state.undo();
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        AssertMapPixelsEqual(state, before_images);

        state.redo();
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileTable()[0], uint16_t { 0U });
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testStatsReconciliationBlankPaddingAndKeepIndexZero()
{
    // Sub-case A: Blank trailing slots 21..255 must not inflate activeCharsBefore or duplicateCharsRemoved.
    static constexpr std::array<std::array<bool, 4>, 4> kFlagSubsets = { {
        { false, false, true, false }, // removeUnusedChars only
        { false, false, false, true }, // removeDuplicateChars only
        { false, false, true, true }, // unused + duplicate chars
        { true, true, true, true }, // all 4 flags
    } };

    for (const std::array<bool, 4>& flags : kFlagSubsets) {
        State state;
        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        tile_properties.tileCount = 4;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph glyph_a = MakeGlyph(1U);
        WriteGlyph(charset, 1, glyph_a);
        WriteGlyph(charset, 2, glyph_a);
        WriteGlyph(charset, 3, MakeGlyph(2U));
        WriteGlyph(charset, 4, MakeGlyph(3U));
        WriteGlyph(charset, 5, MakeGlyph(4U));
        WriteGlyph(charset, 6, MakeGlyph(5U));
        for (int slot = 7; slot <= 20; ++slot) {
            WriteGlyph(charset, slot, MakeGlyph(static_cast<uint8_t>(slot)));
        }

        const std::vector<uint16_t> tile_table = {
            0U,
            0U,
            0U,
            0U,
            1U,
            2U,
            3U,
            4U,
            5U,
            5U,
            6U,
            6U,
            6U,
            5U,
            5U,
            6U,
        };

        QVERIFY(state.assignImportedBuffers(
            charset,
            state.tileColors(),
            QSize(2, 1),
            { { 0U, 1U } },
            { },
            tile_properties,
            tile_table));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = flags[0];
        options.removeDuplicateTiles = flags[1];
        options.removeUnusedChars = flags[2];
        options.removeDuplicateChars = flags[3];
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QCOMPARE(stats.activeCharsBefore, 21); // slots 0..20 only
        QCOMPARE(
            stats.activeCharsBefore - stats.activeCharsAfter,
            stats.unusedCharsRemoved + stats.duplicateCharsRemoved);
        AssertMapPixelsEqual(state, before_images);
    }

    // Sub-case B: keepIndexZero = true vs false when Tile 0 and non-zero Char 0 are unreferenced.
    for (const bool keep_zero : { true, false }) {
        State state;
        State::TileProperties tile_properties;
        tile_properties.size = QSize(1, 1);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        tile_properties.tileCount = 2;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 0, MakeSolidGlyph(0xAAU));
        WriteGlyph(charset, 1, MakeGlyph(9U));

        QVERIFY(state.assignImportedBuffers(
            charset,
            state.tileColors(),
            QSize(2, 1),
            { { 1U, 1U } },
            { },
            tile_properties,
            { 0U, 1U }));

        const MapRenderSnapshot before_images = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeUnusedChars = true;
        options.keepIndexZero = keep_zero;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QCOMPARE(
            stats.activeCharsBefore - stats.activeCharsAfter,
            stats.unusedCharsRemoved + stats.duplicateCharsRemoved);

        if (keep_zero) {
            QVERIFY(!stats.changed);
            QCOMPARE(stats.tilesAfter, 2);
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 1U, 1U }));
        } else {
            QVERIFY(stats.changed);
            QCOMPARE(stats.tilesAfter, 1);
            QCOMPARE(stats.unusedTilesRemoved, 1);
            QCOMPARE(stats.unusedCharsRemoved, 1);
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 0U, 0U }));
            QCOMPARE(state.getTileCharIndex(0, 0, 0), 0);
        }
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testGoldenArmalyteCtmV5Compression()
{
    State state;
    const vchar64::Result<vchar64::ImportReport> import_result = StateImport::loadCTM(
        state,
        SourcePath(QStringLiteral("tests/Armalyte L1-unsuppported.ctm")));
    QVERIFY2(import_result.isOk(), qPrintable(import_result.isOk() ? QString() : import_result.error().detail));
    QCOMPARE(state.maxTiles(), 194);
    QCOMPARE(state.tileProperties().size, QSize(5, 5));
    QVERIFY(state.isArbitraryTileLayout());
    state.clearUndoStack();

    const MapRenderSnapshot raw_armalyte_images = SnapshotMaps(state);

    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = true;
    options.removeDuplicateTiles = true;
    options.removeUnusedChars = true;
    options.removeDuplicateChars = true;
    options.keepIndexZero = true;

    // Armalyte L1-unsuppported.ctm arrives from CharPad already deduplicated
    // (194/194 unique placed tiles, 180/180 unique used glyphs).
    const vchar64::AssetOptimizationStats raw_stats = state.optimizeAssets(options);
    QVERIFY(!raw_stats.changed);
    QCOMPARE(raw_stats.tilesBefore, 194);
    QCOMPARE(raw_stats.tilesAfter, 194);
    QCOMPARE(raw_stats.activeCharsBefore, 180);
    QCOMPARE(raw_stats.activeCharsAfter, 180);
    QCOMPARE(state.undoStack()->count(), 0);

    // Introduce realistic authoring redundancy (duplicated tiles, detached glyphs,
    // and an unused tile) without altering map pixels, then compress back down.
    state.tileDuplicate(1);
    state.tileDuplicate(3);
    state.tileAdd();
    QVERIFY(state.tileDetachSharedChars(5) > 0);
    QVERIFY(state.maxTiles() > 194);
    state.clearUndoStack();

    const MapRenderSnapshot before_images = SnapshotMaps(state);
    const State::CharsetBuffer before_charset = state.charset();
    const State::TileColorsBuffer before_tile_colors = state.tileColors();
    const State::TileProperties before_tile_properties = state.tileProperties();
    const std::vector<uint16_t> before_tile_table = state.tileTable();
    const std::vector<State::MapBuffer> before_maps = state.maps();

    const vchar64::AssetOptimizationPlan plan = vchar64::planAssetOptimization(state, options);
    const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

    QVERIFY(stats.changed);
    QVERIFY(stats.tilesBefore > 194);
    QCOMPARE(stats.tilesAfter, 194);
    QVERIFY(stats.activeCharsBefore > 180);
    QCOMPARE(stats.activeCharsAfter, 180);
    QCOMPARE(
        stats.activeCharsBefore - stats.activeCharsAfter,
        stats.unusedCharsRemoved + stats.duplicateCharsRemoved);
    QCOMPARE(stats.tilesAfter, plan.stats.tilesAfter);
    QCOMPARE(stats.activeCharsAfter, plan.stats.activeCharsAfter);
    AssertMapPixelsEqual(state, before_images);
    AssertMapPixelsEqual(state, raw_armalyte_images);

    const State::CharsetBuffer after_charset = state.charset();
    const State::TileColorsBuffer after_tile_colors = state.tileColors();
    const State::TileProperties after_tile_properties = state.tileProperties();
    const std::vector<uint16_t> after_tile_table = state.tileTable();
    const std::vector<State::MapBuffer> after_maps = state.maps();

    state.undo();
    QCOMPARE(state.charset(), before_charset);
    QCOMPARE(state.tileColors(), before_tile_colors);
    QCOMPARE(state.tileProperties(), before_tile_properties);
    QCOMPARE(state.tileTable(), before_tile_table);
    QCOMPARE(state.maps(), before_maps);
    AssertMapPixelsEqual(state, before_images);

    state.redo();
    QCOMPARE(state.charset(), after_charset);
    QCOMPARE(state.tileColors(), after_tile_colors);
    QCOMPARE(state.tileProperties(), after_tile_properties);
    QCOMPARE(state.tileTable(), after_tile_table);
    QCOMPARE(state.maps(), after_maps);
    AssertMapPixelsEqual(state, before_images);

    const int stack_count = state.undoStack()->count();
    const vchar64::AssetOptimizationStats second_stats = state.optimizeAssets(options);
    QVERIFY(!second_stats.changed);
    QCOMPARE(state.undoStack()->count(), stack_count);

    // Also verify kMapUsageDescending reordering on the 194-tile Armalyte level.
    vchar64::AssetOptimizationOptions sort_options;
    sort_options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
    sort_options.keepIndexZero = true;
    const vchar64::AssetOptimizationStats sort_stats = state.optimizeAssets(sort_options);
    QVERIFY(sort_stats.changed);
    QVERIFY(sort_stats.tilesReordered);
    AssertMapPixelsEqual(state, raw_armalyte_images);
    state.undo();
    QCOMPARE(state.tileTable(), after_tile_table);
    AssertMapPixelsEqual(state, raw_armalyte_images);
}

void TestAssetOptimizer::testTileSortModesLuminancePaletteAndInvariants()
{
    Palette::setActivePalette(Palette::PEPTO);

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::TileProperties tile_properties;
    tile_properties.size = QSize(1, 1);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_properties.tileCount = 6;

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (int slot = 0; slot < 6; ++slot) {
        WriteGlyph(charset, slot, MakeGlyph(static_cast<uint8_t>(slot + 10)));
    }

    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
    tile_colors[0] = 11U; // pinned
    tile_colors[1] = 9U; // Brown MC
    tile_colors[2] = 1U; // White Hi-Res
    tile_colors[3] = 8U; // Orange MC
    tile_colors[4] = 0U; // Black Hi-Res
    tile_colors[5] = 1U; // White Hi-Res duplicate color (for stable_sort check)

    // Usage counts across maps 0 + 1: Tile 3=7x, Tile 5=4x, Tile 1=2x, Tile 2=1x, Tile 4=1x.
    const std::vector<State::MapBuffer> maps = {
        { 3U, 3U, 3U, 3U, 5U, 5U, 1U, 2U },
        { 3U, 3U, 3U, 5U, 5U, 1U, 4U, 0U },
    };
    const std::vector<State::ColorMapBuffer> color_maps = {
        { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U },
        { 8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U },
    };

    QVERIFY(state.assignImportedBuffers(
        charset,
        tile_colors,
        QSize(8, 1),
        maps,
        color_maps,
        tile_properties,
        { 0U, 1U, 2U, 3U, 4U, 5U }));
    state.clearUndoStack();

    const MapRenderSnapshot before_images = SnapshotMaps(state);

    // 1. kColorIndex sort.
    {
        vchar64::AssetOptimizationOptions options;
        options.tileSortMode = vchar64::TileSortMode::kColorIndex;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.tilesReordered);
        // Order: 0(pinned), 4(0), 2(1), 5(1), 3(8), 1(9)
        QCOMPARE(state.tileTable(), (std::vector<uint16_t> { 0U, 4U, 2U, 5U, 3U, 1U }));
        QCOMPARE(state.tileColors()[0], uint8_t { 11U });
        QCOMPARE(state.tileColors()[1], uint8_t { 0U });
        QCOMPARE(state.tileColors()[2], uint8_t { 1U });
        QCOMPARE(state.tileColors()[3], uint8_t { 1U });
        QCOMPARE(state.tileColors()[4], uint8_t { 8U });
        QCOMPARE(state.tileColors()[5], uint8_t { 9U });
        QCOMPARE(state.colorMaps(), color_maps);
        AssertMapPixelsEqual(state, before_images);

        state.undo();
    }

    // 2. kPaletteLuminance + Palette-switch Undo/Redo determinism.
    {
        Palette::setActivePalette(Palette::PEPTO);
        vchar64::AssetOptimizationOptions options;
        options.tileSortMode = vchar64::TileSortMode::kPaletteLuminance;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.tilesReordered);
        // PEPTO: Hi-Res {4(Black=0), 2(White=1), 5(White=1)} before
        // MC {3(8 & 7 == 0 Black, luma 0), 1(9 & 7 == 1 White, luma max)}.
        QCOMPARE(state.tileTable(), (std::vector<uint16_t> { 0U, 4U, 2U, 5U, 3U, 1U }));
        QCOMPARE(state.colorMaps(), color_maps);
        AssertMapPixelsEqual(state, before_images);

        const std::vector<uint16_t> pepto_table = state.tileTable();
        const State::TileColorsBuffer pepto_colors = state.tileColors();
        const std::vector<State::MapBuffer> pepto_maps = state.maps();

        Palette::setActivePalette(Palette::GRAYSCALE);
        state.undo();
        QCOMPARE(state.tileTable(), (std::vector<uint16_t> { 0U, 1U, 2U, 3U, 4U, 5U }));

        state.redo();
        QCOMPARE(state.tileTable(), pepto_table);
        QCOMPARE(state.tileColors(), pepto_colors);
        QCOMPARE(state.maps(), pepto_maps);

        Palette::setActivePalette(Palette::PEPTO);
        state.undo();
    }

    // 3. kMapUsageDescending sort.
    {
        vchar64::AssetOptimizationOptions options;
        options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.tilesReordered);
        // Counts: 3(7x) -> 5(4x) -> 1(2x) -> 2(1x) -> 4(1x) (stable order 2 before 4)
        QCOMPARE(state.tileTable(), (std::vector<uint16_t> { 0U, 3U, 5U, 1U, 2U, 4U }));
        QCOMPARE(state.colorMaps(), color_maps);
        AssertMapPixelsEqual(state, before_images);
    }
}

void TestAssetOptimizer::testNoOpUndoStackAndSignalOrdering()
{
    // Sub-case A: No-op optimization pushes nothing and emits zero signals.
    {
        State state;
        QSignalSpy tile_properties_spy(&state, &State::tilePropertiesUpdated);
        QSignalSpy contents_spy(&state, &State::contentsChanged);

        vchar64::AssetOptimizationOptions empty_options;
        const vchar64::AssetOptimizationStats stats_empty = state.optimizeAssets(empty_options);
        QVERIFY(!stats_empty.changed);
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(tile_properties_spy.count(), 0);
        QCOMPARE(contents_spy.count(), 0);

        vchar64::AssetOptimizationOptions sort_already_sorted;
        sort_already_sorted.tileSortMode = vchar64::TileSortMode::kColorIndex;
        sort_already_sorted.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats_sorted = state.optimizeAssets(sort_already_sorted);
        QVERIFY(!stats_sorted.changed);
        QCOMPARE(state.undoStack()->count(), 0);
        QCOMPARE(tile_properties_spy.count(), 0);
        QCOMPARE(contents_spy.count(), 0);
    }

    // Sub-case B: Signal ordering and _tileIndex clamping BEFORE tilePropertiesUpdated().
    {
        State state;
        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 4, MakeGlyph(31U));

        QVERIFY(state.assignImportedBuffers(
            charset,
            state.tileColors(),
            QSize(2, 1),
            { { 0U, 1U } },
            { },
            tile_properties,
            { }));
        state.setTileIndex(63);
        QCOMPARE(state.getTileIndex(), 63);
        state.clearUndoStack();

        QStringList signal_order;
        int tile_index_during_properties_signal = -1;
        int max_tiles_during_properties_signal = -1;

        connect(&state, &State::tilePropertiesUpdated, this, [&]() {
            signal_order.append(QStringLiteral("tilePropertiesUpdated"));
            tile_index_during_properties_signal = state.getTileIndex();
            max_tiles_during_properties_signal = state.maxTiles();
        });
        connect(&state, &State::tileIndexUpdated, this, [&](int) {
            signal_order.append(QStringLiteral("tileIndexUpdated"));
        });
        connect(&state, &State::charIndexUpdated, this, [&](int) {
            signal_order.append(QStringLiteral("charIndexUpdated"));
        });
        connect(&state, &State::charsetUpdated, this, [&]() {
            signal_order.append(QStringLiteral("charsetUpdated"));
        });
        connect(&state, &State::tileCompositionUpdated, this, [&](int) {
            signal_order.append(QStringLiteral("tileCompositionUpdated"));
        });
        connect(&state, &State::mapContentUpdated, this, [&]() {
            signal_order.append(QStringLiteral("mapContentUpdated"));
        });
        connect(&state, &State::colorPropertiesUpdated, this, [&](int) {
            signal_order.append(QStringLiteral("colorPropertiesUpdated"));
        });
        connect(&state, &State::multicolorModeToggled, this, [&](bool) {
            signal_order.append(QStringLiteral("multicolorModeToggled"));
        });
        connect(&state, &State::contentsChanged, this, [&]() {
            signal_order.append(QStringLiteral("contentsChanged"));
        });

        const QStringList expected_order = {
            QStringLiteral("tilePropertiesUpdated"),
            QStringLiteral("tileIndexUpdated"),
            QStringLiteral("charIndexUpdated"),
            QStringLiteral("charsetUpdated"),
            QStringLiteral("tileCompositionUpdated"),
            QStringLiteral("mapContentUpdated"),
            QStringLiteral("colorPropertiesUpdated"),
            QStringLiteral("multicolorModeToggled"),
            QStringLiteral("contentsChanged"),
        };

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QCOMPARE(max_tiles_during_properties_signal, 2);
        QVERIFY(tile_index_during_properties_signal >= 0);
        QVERIFY(tile_index_during_properties_signal < max_tiles_during_properties_signal);
        QCOMPARE(signal_order, expected_order);

        signal_order.clear();
        state.undo();
        QCOMPARE(signal_order, expected_order);
        QCOMPARE(state.getTileIndex(), 63);

        signal_order.clear();
        state.redo();
        QCOMPARE(signal_order, expected_order);
        QVERIFY(state.getTileIndex() < state.maxTiles());
    }

    // Sub-case C: tileIndexUpdated(0) emits unconditionally even when _tileIndex stayed 0.
    {
        State state;
        State::TileProperties tile_properties;
        tile_properties.size = QSize(2, 2);
        tile_properties.interleaved = 1;
        tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;

        QVERIFY(state.assignImportedBuffers(
            state.charset(),
            state.tileColors(),
            QSize(2, 1),
            { { 0U, 1U } },
            { },
            tile_properties,
            { }));
        state.setTileIndex(0);
        QCOMPARE(state.getTileIndex(), 0);

        QSignalSpy tile_index_spy(&state, &State::tileIndexUpdated);
        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QCOMPARE(tile_index_spy.count(), 1);
        QCOMPARE(tile_index_spy.at(0).at(0).toInt(), 0);
    }
}

void TestAssetOptimizer::testBitmapModesOptimizationScreenColorsAnd16BitTileTable()
{
    // 1. Bitmap Multicolor PER_TILE: 500-char charset, 16-bit _tileTable with chars >= 256,
    //    duplicate tile with SAME glyph + SAME CmxLo but DIFFERENT _tileScreenColors MUST NOT merge,
    //    while duplicate tile with IDENTICAL glyph + CmxLo + _tileScreenColors MUST merge.
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(500);
    WriteGlyph(charset, 300, MakeSolidGlyph(0xAAU));
    WriteGlyph(charset, 301, MakeSolidGlyph(0xAAU)); // duplicate of 300
    WriteGlyph(charset, 450, MakeSolidGlyph(0x55U)); // unused char

    State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer(5);
    colors[0] = 0U;
    colors[1] = 0x0EU;
    colors[2] = 0x0EU;
    colors[3] = 0x0EU;
    colors[4] = 0x09U;

    State::TileScreenColorsBuffer screen_colors = State::makeDefaultTileScreenColorsBuffer(5);
    screen_colors[0] = 0x10U;
    screen_colors[1] = 0x23U;
    screen_colors[2] = 0x45U; // differs from tile 1's screen color -> must NOT merge with tile 1!
    screen_colors[3] = 0x23U; // matches tile 1 in glyph, CmxLo, and screen color -> MUST merge!
    screen_colors[4] = 0x67U; // unused tile -> removed!

    State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 5 };
    std::vector<uint16_t> tile_table = { 0U, 300U, 301U, 301U, 450U };
    State::MapBuffer map = { 0U, 1U, 2U, 3U };
    State::ScreenColorMapBuffer screen_color_map = { 0x11U, 0x22U, 0x33U, 0x44U };

    QVERIFY(state.assignImportedBuffers(
        charset,
        colors,
        QSize(4, 1),
        { map },
        { },
        tile_properties,
        tile_table,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        screen_colors,
        { screen_color_map }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = true;
    options.removeDuplicateTiles = true;
    options.removeUnusedChars = true;
    options.removeDuplicateChars = true;
    options.keepIndexZero = true;

    const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
    QVERIFY(stats.changed);
    QCOMPARE(stats.unusedTilesRemoved, 1); // tile 4
    QCOMPARE(stats.duplicateTilesRemoved, 1); // tile 3 -> tile 1 (tile 2 kept due to 0x45 vs 0x23!)
    QCOMPARE(state.maxTiles(), 3); // tiles 0, 1, 2
    QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0x23U });
    QCOMPARE(state.getScreenColorForTile(2), uint8_t { 0x45U });
    QCOMPARE(state.map()[1], state.map()[3]); // tile 3 merged into tile 1
    QVERIFY(state.map()[1] != state.map()[2]); // tile 2 stayed distinct!
    QCOMPARE(state.screenColorMapAt(0)->at(2), uint8_t { 0x33U }); // _screenColorMaps preserved

    // Undo restores exact 5-tile 16-bit table, 500-char charset, and screen colors.
    state.undo();
    QCOMPARE(state.maxTiles(), 5);
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 300);
    QCOMPARE(state.getTileCharIndex(4, 0, 0), 450);
    QCOMPARE(state.getScreenColorForTile(2), uint8_t { 0x45U });
    QCOMPARE(state.getScreenColorForTile(4), uint8_t { 0x67U });
    state.redo();
    QCOMPARE(state.maxTiles(), 3);
    QCOMPARE(state.getScreenColorForTile(2), uint8_t { 0x45U });
}

void TestAssetOptimizer::testPerCharDefAndMetadataPreservationAndConflictGuards()
{
    // (1) PER_CHAR_DEF + _charMaterials + _tileTags + _tileNames conflict guards & full remap + Undo.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        const State::CharGlyph glyph_a = MakeGlyph(11U);
        const State::CharGlyph glyph_b = MakeGlyph(22U);
        // Chars 1 & 2 have identical glyph_a, DIFFERENT _charColors -> must NOT merge!
        // Chars 3 & 4 have identical glyph_b, SAME _charColors, DIFFERENT _charMaterials -> must NOT merge!
        // Chars 5 & 6 have identical glyph_a, SAME _charColors & _charMaterials as char 1 -> MUST merge into char 1!
        WriteGlyph(charset, 1, glyph_a);
        WriteGlyph(charset, 2, glyph_a);
        WriteGlyph(charset, 3, glyph_b);
        WriteGlyph(charset, 4, glyph_b);
        WriteGlyph(charset, 5, glyph_a);
        WriteGlyph(charset, 6, glyph_a);

        // Tiles (1x1 Arbitrary):
        // Tile 0: char 0 (blank)
        // Tile 1: char 1 (color 2, mat 3, tag 10, name "Wall")
        // Tile 2: char 5 (identical to Tile 1, tag 10, name "Wall" -> duplicate tile, merges into Tile 1)
        // Tile 3: char 6 (identical glyph/color/mat to Tile 1, tag 20 -> DIFFERENT tileTag, must NOT merge!)
        // Tile 4: char 2 (color 9 -> must NOT merge with Tile 1)
        // Tile 5: char 3 (mat 1)
        // Tile 6: char 4 (mat 2)
        // Tile 7: unused tile
        State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
        std::vector<uint16_t> tile_table { 0U, 1U, 5U, 6U, 2U, 3U, 4U, 0U };
        State::MapBuffer map { 0U, 1U, 2U, 3U, 4U, 5U, 6U };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(7, 1),
            { map },
            { },
            tile_properties,
            tile_table,
            State::CHARACTER_MODE_HIRES));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setCharColorDirect(1, 2U);
        state.setCharColorDirect(2, 9U);
        state.setCharColorDirect(3, 5U);
        state.setCharColorDirect(4, 5U);
        state.setCharColorDirect(5, 2U);
        state.setCharColorDirect(6, 2U);
        state.setCharMaterialDirect(1, 3U);
        state.setCharMaterialDirect(2, 3U);
        state.setCharMaterialDirect(3, 1U);
        state.setCharMaterialDirect(4, 2U);
        state.setCharMaterialDirect(5, 3U);
        state.setCharMaterialDirect(6, 3U);
        state.setTileTagDirect(1, 10U);
        state.setTileTagDirect(2, 10U);
        state.setTileTagDirect(3, 20U);
        state.setTileNameDirect(1, QStringLiteral("Wall"));
        state.setTileNameDirect(2, QStringLiteral("Wall"));
        state.setTileNameDirect(3, QStringLiteral("SecretWall"));
        state.clearUndoStack();

        const MapRenderSnapshot before_pixels = SnapshotMaps(state);
        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeDuplicateTiles = true;
        options.removeUnusedChars = true;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QCOMPARE(stats.unusedTilesRemoved, 1); // Tile 7
        QCOMPARE(stats.duplicateTilesRemoved, 1); // Tile 2 -> Tile 1 (Tile 3 kept due to tag 20!)
        QCOMPARE(state.maxTiles(), 6);
        // Tile 3 (now index 2) kept its tag 20 and name "SecretWall" while sharing char 1 with Tile 1!
        QCOMPARE(state.getTileTag(1), uint8_t { 10U });
        QCOMPARE(state.getTileName(1), QStringLiteral("Wall"));
        QCOMPARE(state.getTileTag(2), uint8_t { 20U });
        QCOMPARE(state.getTileName(2), QStringLiteral("SecretWall"));
        QCOMPARE(state.getTileCharIndex(1, 0, 0), state.getTileCharIndex(2, 0, 0));
        // Chars 1 & 2 stayed distinct (colors 2 vs 9), and chars 3 & 4 stayed distinct (mats 1 vs 2).
        const int char_tile1 = state.getTileCharIndex(1, 0, 0);
        const int char_tile4 = state.getTileCharIndex(3, 0, 0);
        const int char_tile5 = state.getTileCharIndex(4, 0, 0);
        const int char_tile6 = state.getTileCharIndex(5, 0, 0);
        QVERIFY(char_tile1 != char_tile4);
        QVERIFY(char_tile5 != char_tile6);
        QCOMPARE(state.charColors()[static_cast<size_t>(char_tile1)], uint8_t { 2U });
        QCOMPARE(state.charColors()[static_cast<size_t>(char_tile4)], uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(char_tile5), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(char_tile6), uint8_t { 2U });
        AssertMapPixelsEqual(state, before_pixels);

        // Undo restores all 5 buffers bit-for-bit.
        state.undo();
        QCOMPARE(state.maxTiles(), 8);
        QCOMPARE(state.getTileTag(3), uint8_t { 20U });
        QCOMPARE(state.getTileName(3), QStringLiteral("SecretWall"));
        QCOMPARE(state.charColors()[2], uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(4), uint8_t { 2U });
    }

    // (2) ECM 4-bank matching & remapping in PER_CHAR_DEF:
    // Physical slots 1 and 2 have identical glyphs, matching bank 0, but DIFFER in bank 1 (65 vs 66) -> must NOT merge!
    // Physical slot 3 has identical glyph AND matches slot 1 across all 4 banks -> MUST merge into slot 1!
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        const State::CharGlyph ecm_glyph = MakeGlyph(77U);
        WriteGlyph(charset, 1, ecm_glyph);
        WriteGlyph(charset, 2, ecm_glyph);
        WriteGlyph(charset, 3, ecm_glyph);

        State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
        std::vector<uint16_t> tile_table { 0U, 65U, 66U, 67U }; // bank 1 of phys 1, 2, 3
        State::MapBuffer map { 0U, 1U, 2U, 3U };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 1),
            { map },
            { },
            tile_properties,
            tile_table,
            State::CHARACTER_MODE_EXTENDED_COLOR));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setCharColorDirect(1, 4U);
        state.setCharColorDirect(2, 4U);
        state.setCharColorDirect(3, 4U);
        state.setCharColorDirect(65, 7U); // bank 1 of phys 1
        state.setCharColorDirect(66, 12U); // bank 1 of phys 2 (differs!)
        state.setCharColorDirect(67, 7U); // bank 1 of phys 3 (matches phys 1!)

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedChars = true;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QCOMPARE(stats.duplicateCharsRemoved, 1); // phys 3 merged into phys 1; phys 2 kept!
        QCOMPARE(state.getTileCharIndex(1, 0, 0), 65);
        QCOMPARE(state.getTileCharIndex(2, 0, 0), 66);
        QCOMPARE(state.getTileCharIndex(3, 0, 0), 65);
        QCOMPARE(state.charColors()[65], uint8_t { 7U });
        QCOMPARE(state.charColors()[66], uint8_t { 12U });
    }
}

void TestAssetOptimizer::testFormulaicNoOpDoesNotConvertToArbitrary()
{
    // 2x2 Formulaic project where all 256 chars are distinct (zero duplicates).
    // Running removeDuplicateChars must report a clean no-op and stay TILE_LAYOUT_FORMULA.
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
    for (int char_index = 0; char_index < 256; ++char_index) {
        State::CharGlyph glyph { };
        glyph[0] = static_cast<uint8_t>(char_index);
        glyph[1] = static_cast<uint8_t>(static_cast<unsigned int>(char_index) ^ 0xA5U);
        glyph[2] = 0x01U;
        WriteGlyph(charset, char_index, glyph);
    }
    State::MapBuffer map(64U, uint16_t { 0U });
    for (size_t tile_index = 0U; tile_index < 64U; ++tile_index) {
        map[tile_index] = static_cast<uint16_t>(tile_index);
    }
    QVERIFY(state.assignImportedBuffers(
        charset,
        State::makeDefaultTileColorsBuffer(),
        QSize(8, 8),
        { map },
        { },
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_HIRES));
    state.clearUndoStack();

    vchar64::AssetOptimizationOptions options;
    options.removeDuplicateChars = true;
    options.keepIndexZero = true;

    const vchar64::AssetOptimizationPlan plan = vchar64::planAssetOptimization(state, options);
    QVERIFY(!plan.stats.changed);
    QVERIFY(!plan.stats.convertedToArbitrary);
    QCOMPARE(plan.afterSnapshot.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
    QCOMPARE(state.getUndoStack()->count(), 0);
}

void TestAssetOptimizer::testAnimationPreservationRemapAndTerrainSetUndo()
{
    // 1. Arbitrary layout: unused-tile removal preserves animation frame tiles,
    //    unused-char removal preserves CharCycleAnimation slots, sorting remaps
    //    both AnimationSet and TerrainSet, and Undo restores TerrainSet masks losslessly.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        const State::CharGlyph glyph_src = MakeGlyph(11U);
        const State::CharGlyph glyph_unused = MakeGlyph(22U);
        const State::CharGlyph glyph_frame1 = MakeGlyph(33U);
        const State::CharGlyph glyph_frame2 = MakeGlyph(44U);
        const State::CharGlyph glyph_terrain = MakeGlyph(55U);
        const State::CharGlyph glyph_cycle_only = MakeGlyph(66U);

        WriteGlyph(charset, 1, glyph_src);
        WriteGlyph(charset, 2, glyph_unused);
        WriteGlyph(charset, 3, glyph_frame1);
        WriteGlyph(charset, 4, glyph_frame2);
        WriteGlyph(charset, 5, glyph_terrain);
        WriteGlyph(charset, 10, glyph_cycle_only);

        // Tiles: 0=blank, 1=sourceTile (map x1), 2=unused (removed), 3=anim frame1,
        // 4=anim frame2, 5=terrain tile (map x3 -> sorts before tile 1 under kMapUsageDescending!).
        State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 6 };
        std::vector<uint16_t> tile_table { 0U, 1U, 2U, 3U, 4U, 5U };
        State::MapBuffer map { 0U, 1U, 5U, 5U, 5U };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(5, 1),
            { map },
            { },
            tile_properties,
            tile_table,
            State::CHARACTER_MODE_HIRES));

        vchar64::AnimationSet anim_set;
        anim_set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Wave"),
            1U,
            {
                vchar64::TileAnimationFrame { 1U, 8U },
                vchar64::TileAnimationFrame { 3U, 8U },
                vchar64::TileAnimationFrame { 4U, 8U },
            },
            false });
        anim_set.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("Cascade"),
            10U,
            vchar64::CycleDirection::kDown,
            4U,
            false });
        state.setAnimationSetDirect(anim_set);

        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("Cave");
        terrain_set.emptyTile = 0U;
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Rock"), QColor(Qt::gray) });
        terrain_set.tileMasks[2U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 0U, 0U } };
        terrain_set.tileMasks[5U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state.setTerrainSetsDirect({ terrain_set });
        state.clearUndoStack();

        const MapRenderSnapshot before_pixels = SnapshotMaps(state);
        const std::vector<vchar64::TerrainSet> before_terrains = state.terrainSets();
        const vchar64::AnimationSet before_animations = state.animationSet();

        QSignalSpy spy_terrains(&state, &State::terrainSetsUpdated);
        QSignalSpy spy_anims(&state, &State::animationsUpdated);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeDuplicateTiles = false;
        options.removeUnusedChars = true;
        options.removeDuplicateChars = false;
        options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
        options.keepIndexZero = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QCOMPARE(stats.unusedTilesRemoved, 1); // Only tile 2 removed; tiles 3 & 4 survived!
        QCOMPARE(state.maxTiles(), 5);
        QVERIFY(spy_terrains.count() >= 1);
        QVERIFY(spy_anims.count() >= 1);
        AssertMapPixelsEqual(state, before_pixels);

        // Tile 5 had highest map usage (3) -> sorted to tile 1; TerrainSet mask moved to tile 1,
        // and removed tile 2's mask was dropped.
        QCOMPARE(state.terrainSets().size(), static_cast<size_t>(1U));
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), static_cast<size_t>(1U));
        QVERIFY(state.terrainSets()[0].tileMasks.count(1U) == 1U);
        QCOMPARE(state.terrainSets()[0].tileMasks.at(1U).edgeBitmask(), static_cast<uint8_t>(0x0FU));

        // AnimationSet sourceTile and frames remapped to tiles whose glyphs match originals.
        QCOMPARE(state.animationSet().tileAnimations.size(), static_cast<size_t>(1U));
        const vchar64::TileAnimation& remapped_anim = state.animationSet().tileAnimations[0];
        QCOMPARE(remapped_anim.frames.size(), static_cast<size_t>(3U));
        const auto read_tile_glyph = [&](uint16_t tile_index) -> State::CharGlyph {
            const int char_index = state.getTileCharIndex(static_cast<int>(tile_index), 0, 0);
            State::CharGlyph out { };
            std::copy_n(state.getCharAtIndex(char_index), 8U, out.data());
            return out;
        };
        QCOMPARE(read_tile_glyph(remapped_anim.sourceTile), glyph_src);
        QCOMPARE(read_tile_glyph(remapped_anim.frames[0].tileIndex), glyph_src);
        QCOMPARE(read_tile_glyph(remapped_anim.frames[1].tileIndex), glyph_frame1);
        QCOMPARE(read_tile_glyph(remapped_anim.frames[2].tileIndex), glyph_frame2);

        // Standalone CharCycleAnimation char 10 survived Stage 3 and remapped to a compacted slot.
        QCOMPARE(state.animationSet().charCycles.size(), static_cast<size_t>(1U));
        const uint16_t remapped_cycle_char = state.animationSet().charCycles[0].charIndex;
        QVERIFY(remapped_cycle_char < 10U);
        State::CharGlyph actual_cycle_glyph { };
        std::copy_n(state.getCharAtIndex(static_cast<int>(remapped_cycle_char)), 8U, actual_cycle_glyph.data());
        QCOMPARE(actual_cycle_glyph, glyph_cycle_only);

        // Undo restores TerrainSet (including tile 2's dropped mask!) and AnimationSet bit-for-bit.
        state.undo();
        QCOMPARE(state.maxTiles(), 6);
        QCOMPARE(state.terrainSets(), before_terrains);
        QCOMPARE(state.animationSet(), before_animations);
        AssertMapPixelsEqual(state, before_pixels);

        // Redo reapplies deterministically.
        state.redo();
        QCOMPARE(state.maxTiles(), 5);
        QVERIFY(state.terrainSets()[0].tileMasks.count(1U) == 1U);
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), static_cast<size_t>(1U));
    }

    // 2. 1x1 Formulaic removeUnusedChars preserves animation frame tiles and ECM charCycle bank bits.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        const State::CharGlyph glyph_a = MakeGlyph(71U);
        const State::CharGlyph glyph_b = MakeGlyph(72U);
        WriteGlyph(charset, 4, glyph_a);
        WriteGlyph(charset, 8, glyph_b);
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 0U, 4U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_HIRES));

        vchar64::AnimationSet anim_set;
        anim_set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Blink"),
            4U,
            { vchar64::TileAnimationFrame { 4U, 6U }, vchar64::TileAnimationFrame { 8U, 6U } },
            false });
        state.setAnimationSetDirect(anim_set);
        state.clearUndoStack();

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        // Char 4 -> 1, Char 8 -> 2 (both survived!).
        QCOMPARE(state.animationSet().tileAnimations[0].sourceTile, static_cast<uint16_t>(1U));
        QCOMPARE(state.animationSet().tileAnimations[0].frames[1].tileIndex, static_cast<uint16_t>(2U));
        State::CharGlyph frame2_glyph { };
        std::copy_n(state.getCharAtIndex(2), 8U, frame2_glyph.data());
        QCOMPARE(frame2_glyph, glyph_b);

        state.undo();
        QCOMPARE(state.animationSet(), anim_set);
    }

    // 3. ECM CharCycleAnimation preserves 0xC0 bank bits when physical slots compact.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        const State::CharGlyph ecm_cycle_glyph = MakeGlyph(88U);
        WriteGlyph(charset, 5, ecm_cycle_glyph); // physical slot 5 -> bank 2 logical index 128 + 5 = 133
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            std::vector<uint16_t> { 0U, 133U },
            State::CHARACTER_MODE_EXTENDED_COLOR));

        vchar64::AnimationSet anim_set;
        anim_set.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("EcmWater"),
            133U, // bank 2 (0x80) | phys 5
            vchar64::CycleDirection::kLeft,
            3U,
            false });
        state.setAnimationSetDirect(anim_set);
        state.clearUndoStack();

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        // Physical slot 5 compacted to 1 while preserving bank 2 (0x80 | 1 == 129).
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(129U));
        state.undo();
        QCOMPARE(state.animationSet().charCycles[0].charIndex, static_cast<uint16_t>(133U));
    }
}

void TestAssetOptimizer::testFormulaSheet1x1RemoveUnusedAndDuplicateChars()
{
    // Verify both a dividing sheet stride (16 -> 256 tiles) and a non-dividing
    // sheet stride (17 -> 15 * 17 = 255 tiles).
    constexpr std::array<int, 2> kSheetStrides = { 16, 17 };

    for (const int sheet_stride : kSheetStrides) {
        const int expected_max_tiles = (sheet_stride == 16) ? 256 : 255;

        // 1. removeUnusedChars must preserve referenced glyphs (never zeroing _charset),
        //    remap _maps and _tileColors, and retain TILE_LAYOUT_FORMULA_SHEET.
        {
            State state;
            state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

            const State::TileProperties tile_properties {
                QSize(1, 1),
                sheet_stride,
                State::TILE_LAYOUT_FORMULA_SHEET,
                0,
            };

            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
            const State::CharGlyph glyph_first = MakeGlyph(44U);
            const State::CharGlyph glyph_second = MakeGlyph(55U);
            const State::CharGlyph glyph_third = MakeGlyph(66U);
            WriteGlyph(charset, 1, MakeGlyph(11U)); // unused
            WriteGlyph(charset, 3, glyph_first); // used
            WriteGlyph(charset, 18, MakeGlyph(22U)); // unused, row 1
            WriteGlyph(charset, 20, glyph_second); // used, row 1
            WriteGlyph(charset, 50, MakeGlyph(33U)); // unused
            WriteGlyph(charset, 240, glyph_third); // used, near end of 255-tile sheet

            State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
            tile_colors[0] = 0x01U;
            tile_colors[1] = 0x04U;
            tile_colors[3] = 0x09U;
            tile_colors[18] = 0x05U;
            tile_colors[20] = 0x0CU;
            tile_colors[50] = 0x06U;
            tile_colors[240] = 0x0EU;

            const std::vector<State::MapBuffer> maps = {
                { 3U, 20U, 240U, 20U, 240U, 3U },
                { 240U, 3U, 20U, 3U, 20U, 240U },
            };

            QVERIFY(state.assignImportedBuffers(
                charset,
                tile_colors,
                QSize(3, 2),
                maps,
                /*newColorMaps=*/ { },
                tile_properties,
                /*tileTable=*/ { }));
            QCOMPARE(state.maxTiles(), expected_max_tiles);
            state.clearUndoStack();

            const MapRenderSnapshot before_images = SnapshotMaps(state);
            const State::CharsetBuffer before_charset = state.charset();
            const State::TileColorsBuffer before_colors = state.tileColors();
            const std::vector<State::MapBuffer> before_maps = state.maps();

            vchar64::AssetOptimizationOptions options;
            options.removeUnusedChars = true;
            options.keepIndexZero = true;

            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QVERIFY(!stats.convertedToArbitrary);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.maxTiles(), expected_max_tiles);
            QCOMPARE(stats.activeCharsBefore, 7);
            QCOMPARE(stats.activeCharsAfter, 4);
            QCOMPARE(stats.unusedCharsRemoved, 3);

            QCOMPARE(ReadGlyph(state.charset(), 0), MakeSolidGlyph(0U));
            QCOMPARE(ReadGlyph(state.charset(), 1), glyph_first);
            QCOMPARE(ReadGlyph(state.charset(), 2), glyph_second);
            QCOMPARE(ReadGlyph(state.charset(), 3), glyph_third);
            QCOMPARE(ReadGlyph(state.charset(), 4), MakeSolidGlyph(0U));
            QCOMPARE(ReadGlyph(state.charset(), 240), MakeSolidGlyph(0U));

            QCOMPARE(state.tileColors()[0], uint8_t { 0x01U });
            QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[2], uint8_t { 0x0CU });
            QCOMPARE(state.tileColors()[3], uint8_t { 0x0EU });
            QCOMPARE(state.tileColors()[20], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.tileColors()[240], State::TILE_COLORS_DEFAULT);
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 1U, 2U, 3U, 2U, 3U, 1U }));
            QCOMPARE(state.mapAt(1), (State::MapBuffer { 3U, 1U, 2U, 1U, 2U, 3U }));
            AssertMapPixelsEqual(state, before_images);

            const State::CharsetBuffer after_charset = state.charset();
            const State::TileColorsBuffer after_colors = state.tileColors();
            const std::vector<State::MapBuffer> after_maps = state.maps();

            state.undo();
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.charset(), before_charset);
            QCOMPARE(state.tileColors(), before_colors);
            QCOMPARE(state.maps(), before_maps);
            AssertMapPixelsEqual(state, before_images);

            state.redo();
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.charset(), after_charset);
            QCOMPARE(state.tileColors(), after_colors);
            QCOMPARE(state.maps(), after_maps);
            AssertMapPixelsEqual(state, before_images);
        }

        // 2. removeDuplicateChars deduplicates identical glyphs across sheet rows,
        //    remaps _maps and _tileColors consistently, and preserves TILE_LAYOUT_FORMULA_SHEET.
        {
            State state;
            state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

            const State::TileProperties tile_properties {
                QSize(1, 1),
                sheet_stride,
                State::TILE_LAYOUT_FORMULA_SHEET,
                0,
            };

            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
            const State::CharGlyph glyph_alpha = MakeGlyph(71U);
            const State::CharGlyph glyph_beta = MakeGlyph(83U);
            const State::CharGlyph glyph_gamma = MakeGlyph(97U);
            WriteGlyph(charset, 2, glyph_alpha);
            WriteGlyph(charset, 19, glyph_alpha); // duplicate of slot 2
            WriteGlyph(charset, 37, glyph_beta);
            WriteGlyph(charset, 55, glyph_gamma); // unique
            WriteGlyph(charset, 241, glyph_beta); // duplicate of slot 37

            State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
            tile_colors[0] = 0x01U;
            tile_colors[2] = 0x09U;
            tile_colors[19] = 0x09U;
            tile_colors[37] = 0x0BU;
            tile_colors[55] = 0x0DU;
            tile_colors[241] = 0x0BU;

            const std::vector<State::MapBuffer> maps = {
                { 2U, 19U, 37U, 241U, 55U, 19U },
            };

            QVERIFY(state.assignImportedBuffers(
                charset,
                tile_colors,
                QSize(3, 2),
                maps,
                /*newColorMaps=*/ { },
                tile_properties,
                /*tileTable=*/ { }));
            QCOMPARE(state.maxTiles(), expected_max_tiles);
            state.clearUndoStack();

            const MapRenderSnapshot before_images = SnapshotMaps(state);
            const State::CharsetBuffer before_charset = state.charset();
            const State::TileColorsBuffer before_colors = state.tileColors();
            const std::vector<State::MapBuffer> before_maps = state.maps();

            vchar64::AssetOptimizationOptions options;
            options.removeDuplicateChars = true;
            options.keepIndexZero = true;

            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QVERIFY(!stats.convertedToArbitrary);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.maxTiles(), expected_max_tiles);
            QCOMPARE(stats.activeCharsBefore, 6);
            QCOMPARE(stats.activeCharsAfter, 4);
            QCOMPARE(stats.duplicateCharsRemoved, 2);

            QCOMPARE(ReadGlyph(state.charset(), 0), MakeSolidGlyph(0U));
            QCOMPARE(ReadGlyph(state.charset(), 1), glyph_alpha);
            QCOMPARE(ReadGlyph(state.charset(), 2), glyph_beta);
            QCOMPARE(ReadGlyph(state.charset(), 3), glyph_gamma);

            QCOMPARE(state.tileColors()[0], uint8_t { 0x01U });
            QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[2], uint8_t { 0x0BU });
            QCOMPARE(state.tileColors()[3], uint8_t { 0x0DU });
            QCOMPARE(state.mapAt(0), (State::MapBuffer { 1U, 1U, 2U, 2U, 3U, 1U }));
            AssertMapPixelsEqual(state, before_images);

            const State::CharsetBuffer after_charset = state.charset();
            const State::TileColorsBuffer after_colors = state.tileColors();
            const std::vector<State::MapBuffer> after_maps = state.maps();

            state.undo();
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.charset(), before_charset);
            QCOMPARE(state.tileColors(), before_colors);
            QCOMPARE(state.maps(), before_maps);
            AssertMapPixelsEqual(state, before_images);

            state.redo();
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, sheet_stride);
            QCOMPARE(state.charset(), after_charset);
            QCOMPARE(state.tileColors(), after_colors);
            QCOMPARE(state.maps(), after_maps);
            AssertMapPixelsEqual(state, before_images);
        }
    }

    // 3. Non-dividing 1x1 2D Sheet (stride 17 -> 255 addressable tiles < 256 chars):
    //    (a) a duplicate residual glyph in unaddressable tail slot 255 with differing
    //        tile_colors[255] and active tile_tags on tile 2 must NOT trigger Arbitrary conversion;
    //    (b) a genuine per-tile color/tag conflict between two addressable tiles (< 255)
    //        MUST convert to Arbitrary while preserving both tiles' metadata.
    {
        constexpr int kNonDividingStride = 17;
        constexpr int kAddressableTiles = 255;
        const State::TileProperties sheet_properties {
            QSize(1, 1),
            kNonDividingStride,
            State::TILE_LAYOUT_FORMULA_SHEET,
            0,
        };

        // 3a. Tail slot 255 duplicates addressable tile 2 with differing color & missing tag.
        {
            State state;
            state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
            const State::CharGlyph shared_glyph = MakeGlyph(109U);
            const State::CharGlyph other_glyph = MakeGlyph(113U);
            WriteGlyph(charset, 2, shared_glyph);
            WriteGlyph(charset, 5, other_glyph);
            WriteGlyph(charset, 255, shared_glyph); // Unaddressable tail char (>= 255).

            State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
            tile_colors[2] = 0x09U;
            tile_colors[5] = 0x0CU;
            tile_colors[255] = 0x0EU; // Differs from tile 2, but slot 255 is unaddressable.

            const std::vector<State::MapBuffer> maps = {
                { 2U, 5U, 2U, 5U },
            };
            QVERIFY(state.assignImportedBuffers(
                charset,
                tile_colors,
                QSize(2, 2),
                maps,
                /*newColorMaps=*/ { },
                sheet_properties,
                /*tileTable=*/ { }));
            QCOMPARE(state.maxTiles(), kAddressableTiles);
            state.setTileTagDirect(2, 7U);
            state.setTileTagDirect(5, 9U);
            state.clearUndoStack();

            const MapRenderSnapshot before_images = SnapshotMaps(state);
            vchar64::AssetOptimizationOptions options;
            options.removeDuplicateChars = true;
            options.keepIndexZero = true;

            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QVERIFY(!stats.convertedToArbitrary);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(state.tileProperties().interleaved, kNonDividingStride);
            QCOMPARE(state.maxTiles(), kAddressableTiles);
            QCOMPARE(stats.duplicateCharsRemoved, 1);
            QCOMPARE(state.getTileTag(1), uint8_t { 7U });
            QCOMPARE(state.getTileTag(2), uint8_t { 9U });
            QCOMPARE(state.tileColors()[1], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[2], uint8_t { 0x0CU });
            AssertMapPixelsEqual(state, before_images);
        }

        // 3b. Two addressable tiles (2 and 19) duplicate glyphs with conflicting color/tag.
        {
            State state;
            state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
            const State::CharGlyph shared_glyph = MakeGlyph(127U);
            WriteGlyph(charset, 2, shared_glyph);
            WriteGlyph(charset, 19, shared_glyph);

            State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
            tile_colors[2] = 0x09U;
            tile_colors[19] = 0x0DU;

            const std::vector<State::MapBuffer> maps = {
                { 2U, 19U, 19U, 2U },
            };
            QVERIFY(state.assignImportedBuffers(
                charset,
                tile_colors,
                QSize(2, 2),
                maps,
                /*newColorMaps=*/ { },
                sheet_properties,
                /*tileTable=*/ { }));
            QCOMPARE(state.maxTiles(), kAddressableTiles);
            state.setTileTagDirect(2, 7U);
            state.setTileTagDirect(19, 11U);
            state.clearUndoStack();

            const MapRenderSnapshot before_images = SnapshotMaps(state);
            vchar64::AssetOptimizationOptions options;
            options.removeDuplicateChars = true;
            options.keepIndexZero = true;

            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QVERIFY(stats.convertedToArbitrary);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
            QCOMPARE(state.tileColors()[2], uint8_t { 0x09U });
            QCOMPARE(state.tileColors()[19], uint8_t { 0x0DU });
            QCOMPARE(state.getTileTag(2), uint8_t { 7U });
            QCOMPARE(state.getTileTag(19), uint8_t { 11U });
            QCOMPARE(state.getTileCharIndex(2, 0, 0), state.getTileCharIndex(19, 0, 0));
            AssertMapPixelsEqual(state, before_images);
        }
    }
}

void TestAssetOptimizer::testDuplicateTilesAndCharsGuardTileAnimationsAndCharCycles()
{
    // 1. B-13: Stage 2 (removeDuplicateTiles) must not collapse a static tile onto a
    //    TileAnimation::sourceTile, two distinct TileAnimations sharing frame-0 art,
    //    or static vs. CharCycleAnimation sub-chars — while still collapsing static duplicates.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_art = MakeGlyph(0x3CU);
        const State::CharGlyph frame_a = MakeGlyph(0x5AU);
        const State::CharGlyph frame_b = MakeGlyph(0xA5U);
        WriteGlyph(charset, 1, shared_art); // static char
        WriteGlyph(charset, 2, frame_a);
        WriteGlyph(charset, 3, frame_b);
        WriteGlyph(charset, 4, shared_art); // cycled char (identical initial art to char 1!)

        // Tiles:
        //  0: blank
        //  1: static tile using char 1
        //  2: static duplicate of tile 1 (MUST deduplicate onto tile 1!)
        //  3: TileAnimation A sourceTile using char 1 (MUST NOT merge with tile 1 or tile 4!)
        //  4: TileAnimation B sourceTile using char 1 (MUST NOT merge with tile 1 or tile 3!)
        //  5: frame A (char 2)
        //  6: frame B (char 3)
        //  7: static tile using cycled char 4 (MUST NOT merge with tile 1!)
        const std::vector<uint16_t> tile_table { 0U, 1U, 1U, 1U, 1U, 2U, 3U, 4U };
        const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 2),
            { State::MapBuffer { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 0U } },
            { },
            props,
            tile_table));

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("AnimA"),
            3U,
            { { 3U, 4U }, { 5U, 4U } },
            false });
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("AnimB"),
            4U,
            { { 4U, 4U }, { 6U, 4U } },
            false });
        animations.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("WaterCycle"),
            4U,
            vchar64::CycleDirection::kDown,
            3U,
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        // Exactly 1 duplicate tile (tile 2 -> tile 1) removed; 0 duplicate chars removed (char 4 is cycled!).
        QCOMPARE(stats.duplicateTilesRemoved, 1);
        QCOMPARE(stats.duplicateCharsRemoved, 0);
        QCOMPARE(state.maxTiles(), 7);

        // Static map cells (0,0) and (1,0) collapsed to the same unanimated tile.
        const uint16_t static_tile = state.map()[0];
        QCOMPARE(state.map()[1], static_tile);
        const uint16_t anim_a_tile = state.map()[2];
        const uint16_t anim_b_tile = state.map()[3];
        const uint16_t cycled_tile = state.map()[6];
        QVERIFY(static_tile != anim_a_tile);
        QVERIFY(static_tile != anim_b_tile);
        QVERIFY(anim_a_tile != anim_b_tile);
        QVERIFY(static_tile != cycled_tile);

        // ResolveAnimatedTile must keep static tile static and animate AnimA & AnimB distinctly.
        QCOMPARE(vchar64::ResolveAnimatedTile(state.animationSet(), static_tile, 4ULL), static_tile);
        QCOMPARE(vchar64::ResolveAnimatedTile(state.animationSet(), anim_a_tile, 4ULL), state.map()[4]);
        QCOMPARE(vchar64::ResolveAnimatedTile(state.animationSet(), anim_b_tile, 4ULL), state.map()[5]);
        QCOMPARE(state.getTileCharIndex(cycled_tile, 0, 0), static_cast<int>(state.animationSet().charCycles[0].charIndex));
        QVERIFY(state.getTileCharIndex(static_tile, 0, 0) != state.getTileCharIndex(cycled_tile, 0, 0));
    }

    // 2. B-14: Stage 4 in 1x1 non-ECM Formulaic mode must convert to Arbitrary layout
    //    when a static tile and a TileAnimation::sourceTile share identical glyph art.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_art = MakeGlyph(0x77U);
        const State::CharGlyph frame1_art = MakeGlyph(0x99U);
        WriteGlyph(charset, 1, shared_art); // static tile 1
        WriteGlyph(charset, 2, shared_art); // animated sourceTile 2
        WriteGlyph(charset, 3, frame1_art); // animation frame 1
        const State::TileProperties formula_props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 1),
            { State::MapBuffer { 1U, 2U, 3U } },
            { },
            formula_props,
            { }));

        vchar64::AnimationSet animations;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Sparkle"),
            2U,
            { { 2U, 4U }, { 3U, 4U } },
            false });
        state.setAnimationSetDirect(animations);
        state.clearUndoStack();

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        // Tiles 1 and 2 remain distinct tile indices sharing one physical char;
        // tile 1 stays static while tile 2 animates to tile 3!
        const uint16_t static_tile = state.map()[0];
        const uint16_t anim_tile = state.map()[1];
        QVERIFY(static_tile != anim_tile);
        QCOMPARE(state.getTileCharIndex(static_tile, 0, 0), state.getTileCharIndex(anim_tile, 0, 0));
        QCOMPARE(vchar64::ResolveAnimatedTile(state.animationSet(), static_tile, 4ULL), static_tile);
        QCOMPARE(vchar64::ResolveAnimatedTile(state.animationSet(), anim_tile, 4ULL), state.map()[2]);
    }
}

void TestAssetOptimizer::testPonytailAuditTerrainMaskPreservation()
{
    // 1. Stage 2 (removeDuplicateTiles) must not merge two visually identical
    //    tiles that carry distinct TerrainSet masks.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 1, MakeSolidGlyph(0xAAU));
        WriteGlyph(charset, 2, MakeSolidGlyph(0xAAU));
        const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U } },
            { },
            props,
            { 0U, 1U, 2U, 2U }));

        vchar64::TerrainSet set;
        set.name = QStringLiteral("Biomes");
        set.emptyTile = 0U;
        set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Cave"), QColor(Qt::darkGray) });
        set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Pit"), QColor(Qt::black) });
        set.tileMasks[1U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        set.tileMasks[2U] = vchar64::TerrainTileMask { 2U, { 2U, 2U, 2U, 2U } };
        state.setTerrainSetsDirect({ set });

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        // Tile 3 (untagged duplicate of glyph 2) collapses into nothing (distinct
        // from tagged Tile 1 & Tile 2), so Tile 1 and Tile 2 stay distinct!
        QVERIFY(state.map()[1] != state.map()[2]);
        QCOMPARE(state.terrainSets()[0].tileMasks.at(state.map()[1]).baseTerrain, uint8_t { 1U });
        QCOMPARE(state.terrainSets()[0].tileMasks.at(state.map()[2]).baseTerrain, uint8_t { 2U });
        QCOMPARE(stats.duplicateTilesRemoved, 0);
    }

    // 2. Stage 4 (removeDuplicateChars in 1x1 Formulaic) converts to Arbitrary
    //    so two identical glyphs with distinct TerrainSet masks share one char
    //    while preserving both terrain rules.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 1, MakeSolidGlyph(0x55U));
        WriteGlyph(charset, 2, MakeSolidGlyph(0x55U));
        const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 1U, 2U } },
            { },
            props,
            { }));

        vchar64::TerrainSet set;
        set.name = QStringLiteral("Biomes");
        set.emptyTile = 0U;
        set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Cave"), QColor(Qt::darkGray) });
        set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Pit"), QColor(Qt::black) });
        set.tileMasks[1U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        set.tileMasks[2U] = vchar64::TerrainTileMask { 2U, { 2U, 2U, 2U, 2U } };
        state.setTerrainSetsDirect({ set });

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.map()[0] != state.map()[1]);
        QCOMPARE(state.getTileCharIndex(state.map()[0], 0, 0), state.getTileCharIndex(state.map()[1], 0, 0));
        QCOMPARE(state.terrainSets()[0].tileMasks.at(state.map()[0]).baseTerrain, uint8_t { 1U });
        QCOMPARE(state.terrainSets()[0].tileMasks.at(state.map()[1]).baseTerrain, uint8_t { 2U });
    }
}

void TestAssetOptimizer::testMultiBankOptimizationActiveOnlyAndAllBanksIsolation()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    state.setMapSize(QSize(4, 1));
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 6 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 1);
    state.setRoomGridDirect(grid);

    // Bank 0: tiles 1 and 2 are identical duplicates (char 1 = 0xAA); tiles 3..5 unused.
    {
        State::CharsetBuffer buf = state.charset();
        std::fill_n(buf.data() + 8U, 8U, uint8_t { 0xAAU });
        state.setCharsetBytes(buf.data(), buf.size());
    }
    state.setTileCharIndex(1, 0, 0, 1);
    state.setTileCharIndex(2, 0, 0, 1);

    // Bank 1 (assigned to Room 1): tiles 1 and 3 are identical duplicates (char 2 = 0x55); tiles 2,4,5 unused.
    const int bank1 = state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    {
        State::CharsetBuffer buf = state.charset();
        std::fill_n(buf.data() + 16U, 8U, uint8_t { 0x55U });
        state.setCharsetBytes(buf.data(), buf.size());
    }
    state.setTileCharIndex(1, 0, 0, 2);
    state.setTileCharIndex(3, 0, 0, 2);

    // Paint Room 0 (Bank 0) with tiles 1 and 2; Room 1 (Bank 1) with tiles 1 and 3.
    state.mapPaint(QPoint(0, 0), 1, false);
    state.mapPaint(QPoint(1, 0), 2, false);
    state.mapPaint(QPoint(2, 0), 1, false);
    state.mapPaint(QPoint(3, 0), 3, false);

    const QImage before_render = DocumentImageRenderer::renderMap(state, 0);

    // 1. Active-bank-only optimization on Bank 0 must compress Bank 0 and leave Bank 1 untouched!
    state.setActiveBankIndex(0);
    vchar64::AssetOptimizationOptions active_only_opts;
    active_only_opts.removeUnusedTiles = true;
    active_only_opts.removeDuplicateTiles = true;
    active_only_opts.removeUnusedChars = true;
    active_only_opts.removeDuplicateChars = true;
    active_only_opts.keepIndexZero = true;
    active_only_opts.optimizeAllBanks = false;

    const vchar64::AssetOptimizationStats stats_active = state.optimizeAssets(active_only_opts);
    QVERIFY(stats_active.changed);
    QCOMPARE(state.maxTilesForBank(0), 2); // tile 0 (index 0) + 1 deduplicated tile
    QCOMPARE(state.maxTilesForBank(1), 6); // Bank 1 completely untouched!
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), state.getTileIndexFromMap(0, QPoint(1, 0)));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), 1);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 0)), 3);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_render);

    // Undo restores Bank 0 cleanly.
    state.undo();
    QCOMPARE(state.maxTilesForBank(0), 6);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 0)), 2);

    // 2. All-banks optimization compresses BOTH Bank 0 and Bank 1 independently!
    vchar64::AssetOptimizationOptions all_banks_opts = active_only_opts;
    all_banks_opts.optimizeAllBanks = true;
    const vchar64::AssetOptimizationStats stats_all = state.optimizeAssets(all_banks_opts);
    QVERIFY(stats_all.changed);
    QCOMPARE(state.maxTilesForBank(0), 2);
    QCOMPARE(state.maxTilesForBank(1), 2);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), state.getTileIndexFromMap(0, QPoint(1, 0)));
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 0)), state.getTileIndexFromMap(0, QPoint(3, 0)));
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_render);

    state.undo();
    QCOMPARE(state.maxTilesForBank(0), 6);
    QCOMPARE(state.maxTilesForBank(1), 6);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_render);
}

void TestAssetOptimizer::testWave1MultiBankFormulaicToArbitraryAndAllBanksUnchanged()
{
    // 1. Single-bank optimization (`optimizeAllBanks == false`) converting a
    //    Formulaic multi-bank project to Arbitrary must materialize inactive
    //    banks instead of leaving them with empty tile tables, and Undo must
    //    restore Formulaic layout cleanly.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setMapSize(QSize(4, 1));
        state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 64 });
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 64);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 1);
        state.setRoomGridDirect(grid);

        // Bank 0 (Room 0): tiles 1 and 2 have identical 2x2 glyphs so removing
        // duplicates forces a Formulaic -> Arbitrary conversion.
        {
            State::CharsetBuffer buf = state.charset();
            for (int c = 0; c < 4; ++c) {
                const uint8_t pattern = static_cast<uint8_t>(0x11U + static_cast<unsigned int>(c));
                std::fill_n(buf.data() + static_cast<size_t>(4 + c) * 8U, 8U, pattern);
                std::fill_n(buf.data() + static_cast<size_t>(8 + c) * 8U, 8U, pattern);
            }
            state.setCharsetBytes(buf.data(), buf.size());
        }

        // Bank 1 (Room 1): distinct glyphs in tile 5 (chars 20..23) and non-zero char 0.
        const int bank1 = state.addCharsetBank(QStringLiteral("InactiveFormulaic"), -1, nullptr, 0, 1);
        QCOMPARE(bank1, 1);
        {
            State::CharsetBuffer buf = state.charset();
            std::fill_n(buf.data(), 8U, uint8_t { 0x81U });
            for (int c = 0; c < 4; ++c) {
                const uint8_t pattern = static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(c));
                std::fill_n(buf.data() + static_cast<size_t>(20 + c) * 8U, 8U, pattern);
            }
            state.setCharsetBytes(buf.data(), buf.size());
        }

        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 2, false);
        state.mapPaint(QPoint(2, 0), 5, false);
        state.mapPaint(QPoint(3, 0), 0, false);

        const QImage before_render = DocumentImageRenderer::renderMap(state, 0);

        state.setActiveBankIndex(0);
        vchar64::AssetOptimizationOptions single_bank_opts;
        single_bank_opts.removeUnusedTiles = true;
        single_bank_opts.removeDuplicateTiles = true;
        single_bank_opts.keepIndexZero = true;
        single_bank_opts.optimizeAllBanks = false;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(single_bank_opts);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QVERIFY(state.maxTilesForBank(0) < 64);
        // Per-bank tileProperties: inactive Bank 1 stays Formulaic with empty tileTable!
        QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
        QVERIFY(state.getTileTableForBank(1).empty());
        QCOMPARE(state.maxTilesForBank(1), 64);
        QCOMPARE(state.getTileCharIndexForBank(1, 5, 0, 0), 20);
        QCOMPARE(state.getTileCharIndexForBank(1, 5, 1, 0), 21);
        QCOMPARE(state.getTileCharIndexForBank(1, 5, 0, 1), 22);
        QCOMPARE(state.getTileCharIndexForBank(1, 5, 1, 1), 23);
        QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_render);

        // Undo must restore Bank 0 to Formulaic mode cleanly.
        state.undo();
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTilesForBank(0), 64);
        QCOMPARE(state.maxTilesForBank(1), 64);
        QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_render);
    }

    // 2. `optimizeAllBanks == true` where Bank 0 converts Formulaic -> Arbitrary
    //    while Bank 1 has zero changes (every tile is used & unique) must not
    //    read a stale/zero `bank.tileCount` and destroy Bank 1's tiles 1..63.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state.setMapSize(QSize(64, 1));
        state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 64 });

        // Bank 0 (Map 0): duplicate tiles 1 & 2, unused tiles 3..63.
        {
            State::CharsetBuffer buf = state.charset();
            for (int c = 0; c < 4; ++c) {
                const uint8_t pattern = static_cast<uint8_t>(0x33U + static_cast<unsigned int>(c));
                std::fill_n(buf.data() + static_cast<size_t>(4 + c) * 8U, 8U, pattern);
                std::fill_n(buf.data() + static_cast<size_t>(8 + c) * 8U, 8U, pattern);
            }
            state.setCharsetBytes(buf.data(), buf.size());
        }
        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 2, false);

        // Bank 1 (Map 1): all 64 tiles painted and unique so Bank 1 has no changes.
        state.mapAdd();
        const int bank1 = state.addCharsetBank(QStringLiteral("FullUniqueBank"), -1, nullptr, 1, -1);
        QCOMPARE(bank1, 1);
        {
            State::CharsetBuffer buf = state.charset();
            for (int t = 0; t < 64; ++t) {
                for (int c = 0; c < 4; ++c) {
                    const int ch = t * 4 + c;
                    buf[static_cast<size_t>(ch) * 8U + 0U] = static_cast<uint8_t>(ch & 0xFF);
                    buf[static_cast<size_t>(ch) * 8U + 1U] = static_cast<uint8_t>((ch ^ 0xA5) & 0xFF);
                }
            }
            state.setCharsetBytes(buf.data(), buf.size());
        }
        state.setMapIndex(1);
        for (int t = 0; t < 64; ++t) {
            state.mapPaint(QPoint(t, 0), t, false);
        }

        // Switch back to Bank 0 / Map 0 so Bank 1 is inactive.
        state.setMapIndex(0);
        state.setActiveBankIndex(0);
        const MapRenderSnapshot before = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions all_banks_opts;
        all_banks_opts.removeUnusedTiles = true;
        all_banks_opts.removeDuplicateTiles = true;
        all_banks_opts.keepIndexZero = true;
        all_banks_opts.optimizeAllBanks = true;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(all_banks_opts);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QVERIFY(state.maxTilesForBank(0) < 64);
        QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
        QVERIFY(state.getTileTableForBank(1).empty());
        QCOMPARE(state.maxTilesForBank(1), 64);
        QCOMPARE(state.getTileCharIndexForBank(1, 63, 1, 1), 255);
        AssertMapPixelsEqual(state, before);

        state.undo();
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTilesForBank(0), 64);
        QCOMPARE(state.maxTilesForBank(1), 64);
        AssertMapPixelsEqual(state, before);
    }

    // 3. Defensive hardening: pushing a single-bank snapshot (`optimizeAllBanks == false`)
    //    directly via `OptimizeAssetsCommand` that converts a multi-bank Formulaic project
    //    to Arbitrary must still materialize inactive banks and capture `_before.banks` for Undo.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setMapSize(QSize(2, 1));
        state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 64 });
        const int bank1 = state.addCharsetBank(QStringLiteral("DefensiveBank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(0);

        State::AssetOptimizationSnapshot single_bank_snapshot;
        single_bank_snapshot.optimizeAllBanks = false;
        single_bank_snapshot.targetBankIndex = 0;
        single_bank_snapshot.activeBankIndex = 0;
        single_bank_snapshot.charset = state.charset();
        single_bank_snapshot.tileColors = state.tileColors();
        single_bank_snapshot.tileScreenColors = state.tileScreenColors();
        single_bank_snapshot.charColors = state.charColors();
        single_bank_snapshot.tileProperties = State::TileProperties {
            QSize(2, 2),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            4
        };
        single_bank_snapshot.tileTable = vchar64::materializeArbitraryTileTable(
            state,
            single_bank_snapshot.tileProperties);
        single_bank_snapshot.maps = state.maps();

        state.getUndoStack()->push(
            new OptimizeAssetsCommand(&state, std::move(single_bank_snapshot), QStringLiteral("Direct Single-Bank")));
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTilesForBank(0), 4);
        QCOMPARE(state.maxTilesForBank(1), 64);
        QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
        QVERIFY(state.getTileTableForBank(1).empty());
        QCOMPARE(state.getTileCharIndexForBank(1, 5, 0, 0), 20);

        state.undo();
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.maxTilesForBank(0), 64);
        QCOMPARE(state.maxTilesForBank(1), 64);
    }
}

void TestAssetOptimizer::testMultiBankOptimizationPreservesUpperBankFontKerning()
{
    const auto build_two_bank_state = [](State& state) {
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);

        // Map 0 (bound to Bank 0) references only tiles 0..3; Map 1 (bound to Bank 1)
        // references all 20 tiles (0..19) so Bank 1 retains 20 tiles under optimization.
        State::MapBuffer map0 { 0U, 1U, 2U, 3U, 1U, 2U, 3U, 0U };
        State::MapBuffer map1(20U);
        for (uint16_t i = 0U; i < 20U; ++i) {
            map1[i] = i;
        }
        QVERIFY(state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            { QSize(4, 2), QSize(5, 4) },
            { map0, map1 },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 10 },
            std::vector<uint16_t> { 0U, 1U, 2U, 3U, 1U, 5U, 6U, 7U, 8U, 9U },
            State::CHARACTER_MODE_HIRES));

        State::CharsetBuffer cs0 = State::makeDefaultCharsetBuffer(256);
        for (int ch = 1; ch < 10; ++ch) {
            WriteGlyph(cs0, ch, MakeGlyph(static_cast<uint8_t>(ch + 10)));
        }
        state.setCharsetBytes(cs0.data(), cs0.size());

        const int bank1_index = state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1_index, 1);
        state.setActiveBankIndex(1);
        State::CharsetBuffer cs1 = State::makeDefaultCharsetBuffer(256);
        std::vector<uint16_t> bank1_table(20U);
        for (int i = 0; i < 20; ++i) {
            WriteGlyph(cs1, i, MakeGlyph(static_cast<uint8_t>(i + 40)));
            bank1_table[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        }
        state.setCharsetBytes(cs1.data(), cs1.size());
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 20 },
            bank1_table));
        state.setMapBankIndex(0, 0);
        state.setMapBankIndex(1, 1);

        state.setActiveBankIndex(0);
        QCOMPARE(state.maxTilesForBank(0), 10);
        QCOMPARE(state.maxTilesForBank(1), 20);
        QCOMPARE(state.maxTilesAcrossBanks(), 20);

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(20U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[1] = vchar64::GlyphSpacingMetric { 0, 5U, U'B' };
        kerning.glyphs[12] = vchar64::GlyphSpacingMetric { 1, 6U, U'A' };
        kerning.glyphs[15] = vchar64::GlyphSpacingMetric { -1, 7U, U'V' };
        kerning.setPairDelta(12U, 15U, -4);
        state.setFontKerningDirect(kerning);
        state.clearUndoStack();
    };

    const vchar64::GlyphSpacingMetric expected_12 { 1, 6U, U'A' };
    const vchar64::GlyphSpacingMetric expected_15 { -1, 7U, U'V' };

    for (const bool optimize_all_banks : { false, true }) {
        State state;
        build_two_bank_state(state);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeDuplicateTiles = true;
        options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
        options.keepIndexZero = true;
        options.optimizeAllBanks = optimize_all_banks;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(state.maxTilesForBank(0) < 10);
        QCOMPARE(state.maxTilesForBank(1), 20);
        QCOMPARE(state.maxTilesAcrossBanks(), 20);
        QVERIFY(state.fontKerning().enabled);
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(20U));
        QCOMPARE(state.fontKerning().glyphs[12], expected_12);
        QCOMPARE(state.fontKerning().glyphs[15], expected_15);
        QCOMPARE(state.fontKerning().pairDelta(12U, 15U), int16_t { -4 });

        state.undo();
        QCOMPARE(state.maxTilesForBank(0), 10);
        QCOMPARE(state.maxTilesForBank(1), 20);
        QCOMPARE(state.fontKerning().glyphs.size(), static_cast<size_t>(20U));
        QCOMPARE(state.fontKerning().glyphs[12], expected_12);
        QCOMPARE(state.fontKerning().glyphs[15], expected_15);
        QCOMPARE(state.fontKerning().pairDelta(12U, 15U), int16_t { -4 });
    }
}

void TestAssetOptimizer::testAuditWave6MultiBankFastPathMixedRoomOverridesAndNonOverrides()
{
    // [#14] Multi-bank AssetOptimizer mixes whole-map fast-path maps (no room overrides)
    // and room-override maps across 3 banks, verifying pixel-for-pixel equivalence,
    // exact remaps, and lossless Undo/Redo for both single-bank and all-banks passes.
    auto build_mixed_state = [](State& state) {
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setMapSize(QSize(4, 2));
        state.mapClear(0);
        state.setRoomGrid(State::RoomGridConfig { true, QSize(2, 2), false });
        state.mapAdd(); // Map 1 (whole-map Bank 1, no room overrides)
        state.mapClear(0);
        state.mapAdd(); // Map 2 (whole-map Bank 2, no room overrides)
        state.mapClear(0);

        // Bank 0: tiles 0..5 where tile 2 duplicates tile 1, tile 4 is unused.
        State::CharsetBuffer cs0 = State::makeDefaultCharsetBuffer(256);
        WriteGlyph(cs0, 1, MakeGlyph(10U));
        WriteGlyph(cs0, 2, MakeGlyph(10U)); // duplicate of 1
        WriteGlyph(cs0, 3, MakeGlyph(20U));
        WriteGlyph(cs0, 4, MakeGlyph(30U)); // unused
        WriteGlyph(cs0, 5, MakeGlyph(40U));
        state.setCharsetBytes(cs0.data(), cs0.size());
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 6 },
            { 0U, 1U, 2U, 3U, 4U, 5U }));

        // Bank 1: tiles 0..5 where tile 3 duplicates tile 1, tile 2 is unused.
        QCOMPARE(state.addCharsetBank(QStringLiteral("Bank1")), 1);
        state.setActiveBankIndex(1);
        State::CharsetBuffer cs1 = State::makeDefaultCharsetBuffer(256);
        WriteGlyph(cs1, 1, MakeGlyph(50U));
        WriteGlyph(cs1, 2, MakeGlyph(60U)); // unused
        WriteGlyph(cs1, 3, MakeGlyph(50U)); // duplicate of 1
        WriteGlyph(cs1, 4, MakeGlyph(70U));
        WriteGlyph(cs1, 5, MakeGlyph(80U));
        state.setCharsetBytes(cs1.data(), cs1.size());
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 6 },
            { 0U, 1U, 2U, 3U, 4U, 5U }));

        // Bank 2: tiles 0..3 where tile 2 duplicates tile 1, tile 3 is unused.
        QCOMPARE(state.addCharsetBank(QStringLiteral("Bank2")), 2);
        state.setActiveBankIndex(2);
        State::CharsetBuffer cs2 = State::makeDefaultCharsetBuffer(256);
        WriteGlyph(cs2, 1, MakeGlyph(90U));
        WriteGlyph(cs2, 2, MakeGlyph(90U)); // duplicate of 1
        WriteGlyph(cs2, 3, MakeGlyph(100U)); // unused
        state.setCharsetBytes(cs2.data(), cs2.size());
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            { 0U, 1U, 2U, 3U }));

        // Map 0: Room 0 uses Bank 0 (tiles 1, 2, 3), Room 1 overrides to Bank 1 (tiles 1, 3, 5).
        state.setMapBankIndex(0, 0);
        state.setRoomBankOverride(0, 1, 1);
        state.setMapIndex(0);
        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 2, false); // Bank 0 duplicate -> merges into 1
        state.mapPaint(QPoint(0, 1), 3, false);
        state.mapPaint(QPoint(1, 1), 5, false);
        state.mapPaint(QPoint(2, 0), 1, false); // Bank 1
        state.mapPaint(QPoint(3, 0), 3, false); // Bank 1 duplicate -> merges into 1
        state.mapPaint(QPoint(2, 1), 5, false); // Bank 1

        // Map 1: whole-map Bank 1 (no room overrides) using tiles 1, 3, 4.
        state.setMapBankIndex(1, 1);
        state.setMapIndex(1);
        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 3, false); // duplicate -> merges into 1
        state.mapPaint(QPoint(2, 0), 4, false);

        // Map 2: whole-map Bank 2 (no room overrides) using tiles 1, 2.
        state.setMapBankIndex(2, 2);
        state.setMapIndex(2);
        state.mapPaint(QPoint(0, 0), 1, false);
        state.mapPaint(QPoint(1, 0), 2, false); // duplicate -> merges into 1

        state.setMapIndex(0);
        state.setActiveBankIndex(0);
        state.clearUndoStack();
    };

    for (const bool all_banks : { false, true }) {
        State state;
        build_mixed_state(state);
        const MapRenderSnapshot before = SnapshotMaps(state);

        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        options.removeDuplicateTiles = true;
        options.removeUnusedChars = true;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        options.optimizeAllBanks = all_banks;

        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        for (int map_idx = 0; map_idx < state.getMapCount(); ++map_idx) {
            const QImage after_opaque = DocumentImageRenderer::renderMap(state, map_idx, false);
            const QImage after_trans = DocumentImageRenderer::renderMap(state, map_idx, true);
            QVERIFY2(
                after_opaque == before.opaque[static_cast<size_t>(map_idx)],
                qPrintable(QStringLiteral("all_banks=%1 map=%2 opaque mismatch (activeBank=%3, mapBank=%4)")
                        .arg(all_banks)
                        .arg(map_idx)
                        .arg(state.activeBankIndex())
                        .arg(state.mapBankIndex(map_idx))));
            QVERIFY2(
                after_trans == before.transparent[static_cast<size_t>(map_idx)],
                qPrintable(QStringLiteral("all_banks=%1 map=%2 transparent mismatch").arg(all_banks).arg(map_idx)));
        }

        // Bank 0 always optimizes (tile 4 unused, tile 2 duplicate -> 4 tiles remain).
        QCOMPARE(state.maxTilesForBank(0), 4);
        QCOMPARE(state.maps()[0][0U], state.maps()[0][1U]);

        if (all_banks) {
            // Bank 1 removes tile 2 (unused) and merges tile 3 -> 1 (4 tiles remain).
            QCOMPARE(state.maxTilesForBank(1), 4);
            // Both room-override Map 0 Room 1 AND whole-map Map 1 merged duplicate tile 3 -> 1.
            QCOMPARE(state.maps()[0][2U], state.maps()[0][3U]);
            QCOMPARE(state.maps()[1][0U], state.maps()[1][1U]);
            // Bank 2 removes tile 3 (unused) and merges tile 2 -> 1 (2 tiles remain).
            QCOMPARE(state.maxTilesForBank(2), 2);
            QCOMPARE(state.maps()[2][0U], state.maps()[2][1U]);
        } else {
            // Untouched banks & maps stay completely unchanged.
            QCOMPARE(state.maxTilesForBank(1), 6);
            QCOMPARE(state.maxTilesForBank(2), 4);
            QCOMPARE(state.maps()[1][1U], uint16_t { 3U });
            QCOMPARE(state.maps()[2][1U], uint16_t { 2U });
        }

        state.undo();
        QCOMPARE(state.maxTilesForBank(0), 6);
        QCOMPARE(state.maxTilesForBank(1), 6);
        QCOMPARE(state.maxTilesForBank(2), 4);
        QCOMPARE(SnapshotMaps(state).opaque, before.opaque);
    }
}

void TestAssetOptimizer::testPonytailAuditMultiBankEqualSizePreservesInactiveBankKerning()
{
    // #5: Two equal-sized 64-tile Arbitrary banks; shrinking Bank 0 to 10 tiles
    // must preserve Bank 1's kerning metrics and pairs on tiles >= 10.
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 }));
    state.setMapSize(QSize(16, 4));
    state.mapClear(0);
    state.clearUndoStack();
    for (int tile_index = 0; tile_index < 10; ++tile_index) {
        state.setTileCharIndex(tile_index, 0, 0, tile_index, false);
        state.mapPaint(QPoint(tile_index, 0), tile_index, false);
    }
    const int bank1 = state.addCharsetBank(QStringLiteral("Bank1"), 0);
    QCOMPARE(bank1, 1);
    QCOMPARE(state.maxTilesForBank(0), 64);
    QCOMPARE(state.maxTilesForBank(1), 64);
    state.setActiveBankIndex(0);

    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.normalize(64, 8);
    kerning.glyphs[20].codePoint = U'A';
    kerning.glyphs[20].advanceWidth = 6U;
    kerning.glyphs[21].codePoint = U'V';
    kerning.glyphs[21].advanceWidth = 7U;
    kerning.pairs.push_back(vchar64::KerningPair { 20U, 21U, -2 });
    state.setFontKerningDirect(kerning);

    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = true;
    options.removeDuplicateTiles = false;
    options.removeUnusedChars = false;
    options.removeDuplicateChars = false;
    options.optimizeAllBanks = false;

    const vchar64::AssetOptimizationPlan plan = vchar64::planAssetOptimization(state, options);
    QVERIFY(plan.stats.changed);
    QCOMPARE(plan.stats.tilesAfter, 10);
    QVERIFY(plan.afterSnapshot.fontKerning.enabled);
    QCOMPARE(plan.afterSnapshot.fontKerning.glyphs.size(), size_t { 64U });
    QCOMPARE(plan.afterSnapshot.fontKerning.glyphs[20].codePoint, char32_t { U'A' });
    QCOMPARE(plan.afterSnapshot.fontKerning.glyphs[20].advanceWidth, uint16_t { 6U });
    QCOMPARE(plan.afterSnapshot.fontKerning.pairs.size(), size_t { 1U });
    QCOMPARE(plan.afterSnapshot.fontKerning.pairs[0].leftTile, uint16_t { 20U });
    QCOMPARE(plan.afterSnapshot.fontKerning.pairs[0].rightTile, uint16_t { 21U });
    QCOMPARE(plan.afterSnapshot.fontKerning.pairs[0].deltaPx, int16_t { -2 });
}

void TestAssetOptimizer::testPerBankHeterogeneousOptimizeSingleAndAllBanksUndo()
{
    State state;
    // Bank 0 (Map 0): Bitmap Multicolor, PER_CHAR, 1x1 Formulaic, 400 chars with duplicates & unused glyphs.
    State::CharsetBuffer bmp_charset = State::makeDefaultCharsetBuffer(400);
    WriteGlyph(bmp_charset, 1, MakeGlyph(0x5AU));
    WriteGlyph(bmp_charset, 2, MakeGlyph(0x5AU)); // Duplicate of char 1.
    WriteGlyph(bmp_charset, 350, MakeGlyph(0xC3U)); // Distinct glyph > 256.
    WriteGlyph(bmp_charset, 380, MakeGlyph(0x3CU)); // Unused glyph > 256.
    State::MapBuffer map0(16U, uint16_t { 0U });
    map0[0] = 1U;
    map0[1] = 2U;
    map0[2] = 350U;
    State::ColorMapBuffer map0_colors(16U, uint8_t { 14U });
    State::ScreenColorMapBuffer map0_screen(16U, State::packScreenColor(5U, 7U));
    QVERIFY(state.assignImportedBuffers(
        bmp_charset,
        State::makeDefaultTileColorsBuffer(400),
        QSize(4, 4),
        { map0 },
        { map0_colors },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 400 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::makeDefaultTileScreenColorsBuffer(400),
        { map0_screen }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

    // Map 1 + Bank 1: Text Multicolor, PER_CHAR_DEF, 2x2 Formulaic (64 tiles) with duplicate tiles 1 & 2.
    state.mapAdd();
    const int bank1 = state.addCharsetBank(
        QStringLiteral("Text2x2"),
        -1,
        nullptr,
        1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank1, 1);
    state.setActiveBankIndex(bank1);
    {
        State::CharsetBuffer text_charset = State::makeDefaultCharsetBuffer(256);
        for (int c = 0; c < 4; ++c) {
            const uint8_t pattern = static_cast<uint8_t>(0x21U + static_cast<unsigned int>(c));
            WriteGlyph(text_charset, 4 + c, MakeGlyph(pattern)); // Tile 1
            WriteGlyph(text_charset, 8 + c, MakeGlyph(pattern)); // Tile 2 (duplicate of Tile 1)
            WriteGlyph(text_charset, 12 + c, MakeGlyph(static_cast<uint8_t>(0x80U + static_cast<unsigned int>(c)))); // Tile 3
        }
        state.setCharsetBytes(text_charset.data(), text_charset.size());
    }
    state.setMapIndex(1);
    state.mapPaint(QPoint(0, 0), 1, false);
    state.mapPaint(QPoint(1, 0), 2, false);
    state.mapPaint(QPoint(2, 0), 3, false);

    // Attach 2x2-width kerning (14px > Bank 0's 8px width!) on surviving glyph 1
    // to verify kerning width is normalized against maxTileWidthAcrossBanks() * 8 (16px).
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.normalize(400, 16);
    kerning.glyphs[1].advanceWidth = 14U;
    state.setFontKerningDirect(kerning);
    state.clearUndoStack();

    const QImage before_map0 = DocumentImageRenderer::renderMap(state, 0);
    const QImage before_map1 = DocumentImageRenderer::renderMap(state, 1);

    // 1. Single-bank optimize on Bank 0 (1x1 Bitmap) while keeping Bank 1 (2x2 Text) untouched.
    state.setActiveBankIndex(0);
    vchar64::AssetOptimizationOptions single_opts;
    single_opts.removeUnusedTiles = true;
    single_opts.removeDuplicateTiles = true;
    single_opts.removeUnusedChars = true;
    single_opts.removeDuplicateChars = true;
    single_opts.keepIndexZero = true;
    single_opts.optimizeAllBanks = false;

    const vchar64::AssetOptimizationStats single_stats = state.optimizeAssets(single_opts);
    QVERIFY(single_stats.changed);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
    QVERIFY(state.getTileTableForBank(1).empty());
    QCOMPARE(state.maxTilesForBank(1), 64);
    QCOMPARE(state.fontKerning().glyphs[1].advanceWidth, uint16_t { 14U });
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_map0);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 1), before_map1);

    // 2. Landmine #19 cross-mode undo trap: switch active bank to Text Bank 1 (256 chars),
    //    then undo Bank 0's optimization (400-char Bitmap)! Must NOT silently abort and must
    //    emit colorPropertiesUpdated(PEN_MULTICOLOR1/2) + tileColorUpdated(-1) (Finding #4).
    const auto spyHasPen = [](const QSignalSpy& spy, int pen) -> bool {
        for (int i = 0; i < spy.size(); ++i) {
            if (spy.at(i).at(0).toInt() == pen) {
                return true;
            }
        }
        return false;
    };
    QSignalSpy color_spy(&state, &State::colorPropertiesUpdated);
    QSignalSpy tile_color_spy(&state, &State::tileColorUpdated);

    state.setActiveBankIndex(bank1);
    QCOMPARE(state.activeCharCount(), 256);
    color_spy.clear();
    tile_color_spy.clear();
    state.undo();
    QCOMPARE(state.activeBankIndex(), 0);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.tilePropertiesForBank(0).layoutMode, State::TILE_LAYOUT_FORMULA);
    QCOMPARE(state.activeCharCountForBank(0), 400);
    QCOMPARE(state.maxTilesForBank(0), 400);
    QCOMPARE(state.fontKerning().glyphs[1].advanceWidth, uint16_t { 14U });
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_map0);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 1), before_map1);
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR1));
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR2));
    QVERIFY(spyHasPen(tile_color_spy, -1));

    // 2B. Reverse single-bank cross-mode undo (Bitmap -> Text, where !isBitmapMode() after undo):
    //     optimize Bank 1 (Text MC, PER_CHAR_DEF), switch to Bank 0 (Bitmap MC, PER_CHAR),
    //     undo, and verify MC1/MC2 + tileColorUpdated(-1) still fire cleanly.
    state.setActiveBankIndex(bank1);
    const vchar64::AssetOptimizationStats bank1_stats = state.optimizeAssets(single_opts);
    QVERIFY(bank1_stats.changed);
    state.setActiveBankIndex(0);
    color_spy.clear();
    tile_color_spy.clear();
    state.undo();
    QCOMPARE(state.activeBankIndex(), bank1);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR1));
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR2));
    QVERIFY(spyHasPen(tile_color_spy, -1));

    // 3. `optimizeAllBanks = true`: optimize both Bank 0 (1x1 Bitmap) and Bank 1 (2x2 Text) in one command.
    state.setActiveBankIndex(0);
    vchar64::AssetOptimizationOptions all_opts = single_opts;
    all_opts.optimizeAllBanks = true;
    const vchar64::AssetOptimizationStats all_stats = state.optimizeAssets(all_opts);
    QVERIFY(all_stats.changed);
    QCOMPARE(state.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(state.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(state.tilePropertiesForBank(0).size, QSize(1, 1));
    QCOMPARE(state.tilePropertiesForBank(1).size, QSize(2, 2));
    QVERIFY(state.maxTilesForBank(1) < 64);
    QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(state.fontKerning().glyphs[1].advanceWidth, uint16_t { 14U });
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_map0);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 1), before_map1);

    // Single undo from Text Bank 1 back to Bitmap Bank 0 restores both banks and emits MC1/MC2 + tileColorUpdated(-1).
    state.setActiveBankIndex(bank1);
    color_spy.clear();
    tile_color_spy.clear();
    state.undo();
    QCOMPARE(state.activeBankIndex(), 0);
    QCOMPARE(state.tilePropertiesForBank(0).layoutMode, State::TILE_LAYOUT_FORMULA);
    QCOMPARE(state.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
    QCOMPARE(state.maxTilesForBank(0), 400);
    QCOMPARE(state.maxTilesForBank(1), 64);
    QCOMPARE(state.fontKerning().glyphs[1].advanceWidth, uint16_t { 14U });
    QCOMPARE(DocumentImageRenderer::renderMap(state, 0), before_map0);
    QCOMPARE(DocumentImageRenderer::renderMap(state, 1), before_map1);
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR1));
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR2));
    QVERIFY(spyHasPen(tile_color_spy, -1));

    // Also verify `optimizeAllBanks = true` undo transitioning Bitmap -> Text emits MC1/MC2 + tileColorUpdated(-1).
    state.setActiveBankIndex(bank1);
    const vchar64::AssetOptimizationStats all_stats_from_text = state.optimizeAssets(all_opts);
    QVERIFY(all_stats_from_text.changed);
    state.setActiveBankIndex(0);
    color_spy.clear();
    tile_color_spy.clear();
    state.undo();
    QCOMPARE(state.activeBankIndex(), bank1);
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR1));
    QVERIFY(spyHasPen(color_spy, State::PEN_MULTICOLOR2));
    QVERIFY(spyHasPen(tile_color_spy, -1));
}

void TestAssetOptimizer::testFormulaicToArbitraryActiveCharAccounting()
{
    // 1. Stage 2 converting 1x1 Formulaic to Arbitrary with keepIndexZero = false:
    //    newly materialized blank Tile 0 in `_tileTable` must not inflate `activeCharsAfter`
    //    above `activeCharsBefore`.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(0x31U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        options.keepIndexZero = false;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QCOMPARE(stats.activeCharsBefore, 2);
        QCOMPARE(stats.activeCharsAfter, 2);
        QVERIFY(stats.activeCharsAfter <= stats.activeCharsBefore);
    }

    // 2. Stage 2 converting 1x1 Formulaic to Arbitrary when an unplaced blank tile carries
    //    distinct metadata (`tile_tags[3] = 5`): surviving blank Tile 3 in `_tileTable`
    //    must not push `activeCharsAfter > activeCharsBefore`.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(0x47U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));
        state.setTileTagDirect(3, 5U);

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QCOMPARE(stats.activeCharsBefore, 3);
        QCOMPARE(stats.activeCharsAfter, 3);
        QVERIFY(stats.activeCharsAfter <= stats.activeCharsBefore);
    }

    // 3. Stage 4 converting 1x1 Formulaic to Arbitrary on a PER_TILE color conflict with
    //    non-blank slot 0 (`@`): the unplaced blank fallback char slot must not mask the
    //    reclaimed duplicate char or inflate `activeCharsAfter`.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        WriteGlyph(charset, 0, MakeGlyph(99U));
        const State::CharGlyph shared_glyph = MakeGlyph(42U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[0] = 0x08U;
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x0BU;
        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(3, 1),
            { State::MapBuffer { 0U, 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(stats.activeCharsBefore, 3);
        QCOMPARE(stats.activeCharsAfter, 2);
        QCOMPARE(
            stats.activeCharsBefore - stats.activeCharsAfter,
            stats.unusedCharsRemoved + stats.duplicateCharsRemoved);
    }

    // 4. Stage 4 conflict in 1x1 Formulaic with blank slot 0 and keepIndexZero = false.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(63U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer();
        tile_colors[1] = 0x09U;
        tile_colors[2] = 0x0CU;
        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(2, 1),
            { State::MapBuffer { 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = false;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(stats.activeCharsBefore, 2);
        QCOMPARE(stats.activeCharsAfter, 1);
        QCOMPARE(
            stats.activeCharsBefore - stats.activeCharsAfter,
            stats.unusedCharsRemoved + stats.duplicateCharsRemoved);
    }
}

void TestAssetOptimizer::testTileNameDistinctnessPreservedInStage2AndStage4()
{
    // 1. Stage 2 (`removeDuplicateTiles`): distinct tile names (`"Wall"` vs `"SecretWall"`
    //    and `"Wall"` vs `""`) block merging, while identical names (`"Wall"` vs `"Wall"`) merge.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(0x55U);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);
        WriteGlyph(charset, 3, shared_glyph);
        WriteGlyph(charset, 4, shared_glyph);

        const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 5 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(5, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U, 4U } },
            { },
            props,
            { 0U, 1U, 2U, 3U, 4U }));
        state.setTileNameDirect(1, QStringLiteral("Wall"));
        state.setTileNameDirect(2, QStringLiteral("SecretWall"));
        // Tile 3 stays unnamed (`""`).
        state.setTileNameDirect(4, QStringLiteral("Wall"));
        state.clearUndoStack();

        const MapRenderSnapshot before_pixels = SnapshotMaps(state);
        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QCOMPARE(stats.duplicateTilesRemoved, 1); // Only Tile 4 ("Wall") -> Tile 1 ("Wall")
        QCOMPARE(state.maxTiles(), 4);
        const uint16_t wall_tile = state.map()[1];
        const uint16_t secret_tile = state.map()[2];
        const uint16_t unnamed_tile = state.map()[3];
        QCOMPARE(state.map()[4], wall_tile);
        QVERIFY(wall_tile != secret_tile);
        QVERIFY(wall_tile != unnamed_tile);
        QVERIFY(secret_tile != unnamed_tile);
        QCOMPARE(state.getTileName(wall_tile), QStringLiteral("Wall"));
        QCOMPARE(state.getTileName(secret_tile), QStringLiteral("SecretWall"));
        QVERIFY(state.getTileName(unnamed_tile).isEmpty());
        AssertMapPixelsEqual(state, before_pixels);

        state.undo();
        QCOMPARE(state.maxTiles(), 5);
        QCOMPARE(state.getTileName(2), QStringLiteral("SecretWall"));
        QCOMPARE(state.getTileName(4), QStringLiteral("Wall"));
    }

    // 2. Stage 4 (`removeDuplicateChars`) in 1x1 non-ECM Formulaic `GLOBAL` color mode
    //    (no tags/animations/terrains): distinct names (`"Wall"` vs `"SecretWall"` and
    //    `"Wall"` vs `""`) convert to Arbitrary so both tiles share the physical char
    //    while keeping distinct tile indices and names.
    for (const QString& second_name : { QStringLiteral("SecretWall"), QString() }) {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(0x6AU);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 1),
            { State::MapBuffer { 0U, 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));
        state.setTileNameDirect(1, QStringLiteral("Wall"));
        if (!second_name.isEmpty()) {
            state.setTileNameDirect(2, second_name);
        }
        state.clearUndoStack();

        const MapRenderSnapshot before_pixels = SnapshotMaps(state);
        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(stats.convertedToArbitrary);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(stats.activeCharsBefore - stats.activeCharsAfter, 1);
        const uint16_t tile_one = state.map()[1];
        const uint16_t tile_two = state.map()[2];
        QVERIFY(tile_one != tile_two);
        QCOMPARE(state.getTileCharIndex(tile_one, 0, 0), state.getTileCharIndex(tile_two, 0, 0));
        QCOMPARE(state.getTileName(tile_one), QStringLiteral("Wall"));
        QCOMPARE(state.getTileName(tile_two), second_name);
        AssertMapPixelsEqual(state, before_pixels);

        state.undo();
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.getTileName(1), QStringLiteral("Wall"));
        QCOMPARE(state.getTileName(2), second_name);
    }

    // 3. Stage 4 control: identical names (`"Wall"` vs `"Wall"`) in 1x1 Formulaic stay Formulaic.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        const State::CharGlyph shared_glyph = MakeGlyph(0x7CU);
        WriteGlyph(charset, 1, shared_glyph);
        WriteGlyph(charset, 2, shared_glyph);

        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(3, 1),
            { State::MapBuffer { 0U, 1U, 2U } },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { }));
        state.setTileNameDirect(1, QStringLiteral("Wall"));
        state.setTileNameDirect(2, QStringLiteral("Wall"));

        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        options.keepIndexZero = true;
        const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);

        QVERIFY(stats.changed);
        QVERIFY(!stats.convertedToArbitrary);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(stats.duplicateCharsRemoved, 1);
        QCOMPARE(state.map()[1], state.map()[2]);
        QCOMPARE(state.getTileName(state.map()[1]), QStringLiteral("Wall"));
    }
}

QTEST_GUILESS_MAIN(TestAssetOptimizer)

#include "tst_assetoptimizer.moc"
