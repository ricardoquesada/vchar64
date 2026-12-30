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

// Headless QTEST_GUILESS_MAIN suite covering materials, terrains, stamps, and editing tools:
// - TileStamp, StampMemory, ComputeBresenhamLine, and ComputeRectPoints
// - MaterialPalette, v6 "MTNM" serialization, and ASM/C MAT_* exports
// - TerrainSet (kEdge4 & kCorner4 autotiling, partial-set fallback, v6 "TRRN")
// - Pixel tools (2x2 batch paint, 4-connected flood fill, reflect H/V, swap pens)
// - Reference-auto-corrected swapChars, swapTiles, charInsertAt, charDeleteAt
// - Sparse mapPaintCells, mapFlip H/V, mapScroll, mapCrop, and tile/char usage queries
// - End-to-end .vchar64proj v6 round-trip persistence

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QUndoStack>
#include <QtTest>

#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "core/tilestamp.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::FindC17Compiler;
using ::vchar64::test::ReadWholeFile;
using ::vchar64::test::VerifyC17SyntaxWithHostCompiler;

// Builds a complete 16-tile kEdge4 TerrainSet where tile index `base_tile + mask`
// encodes NESW connectivity bitmask `mask` (`0..15`) for terrain ID `1`.
vchar64::TerrainSet MakeFullEdge4TerrainSet(uint16_t base_tile, uint16_t empty_tile)
{
    vchar64::TerrainSet terrain_set;
    terrain_set.name = QStringLiteral("Walls");
    terrain_set.matchType = vchar64::TerrainMatchType::kEdge4;
    terrain_set.emptyTile = empty_tile;
    terrain_set.terrains.push_back(vchar64::TerrainEntry {
        QStringLiteral("Stone"),
        vchar64::TerrainSet::defaultTerrainColor(1) });

    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tile_mask;
        tile_mask.baseTerrain = 1U;
        for (int side = 0; side < 4; ++side) {
            if ((mask & (1U << static_cast<unsigned int>(side))) != 0U) {
                tile_mask.sides[static_cast<size_t>(side)] = 1U;
            }
        }
        terrain_set.tileMasks[static_cast<uint16_t>(base_tile + mask)] = tile_mask;
    }
    return terrain_set;
}

// Builds a complete 16-tile kCorner4 Wang TerrainSet where tile index `base_tile + mask`
// encodes corner occupancy bitmask `mask` (`bit0=NW, bit1=NE, bit2=SW, bit3=SE`).
vchar64::TerrainSet MakeFullCorner4TerrainSet(uint16_t base_tile, uint16_t empty_tile)
{
    vchar64::TerrainSet terrain_set;
    terrain_set.name = QStringLiteral("Shore");
    terrain_set.matchType = vchar64::TerrainMatchType::kCorner4;
    terrain_set.emptyTile = empty_tile;
    terrain_set.terrains.push_back(vchar64::TerrainEntry {
        QStringLiteral("Grass"),
        vchar64::TerrainSet::defaultTerrainColor(1) });

    for (uint8_t mask = 1U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tile_mask;
        tile_mask.baseTerrain = 0U;
        for (int corner = 0; corner < 4; ++corner) {
            if ((mask & (1U << static_cast<unsigned int>(corner))) != 0U) {
                tile_mask.sides[static_cast<size_t>(corner)] = 1U;
            }
        }
        terrain_set.tileMasks[static_cast<uint16_t>(base_tile + mask)] = tile_mask;
    }
    return terrain_set;
}

// Applies a list of `TerrainCellUpdate` records into a flat row-major map buffer.
void ApplyTerrainUpdates(
    std::vector<uint16_t>& map,
    const QSize& map_size,
    const std::vector<vchar64::TerrainCellUpdate>& updates)
{
    for (const vchar64::TerrainCellUpdate& update : updates) {
        const size_t offset = static_cast<size_t>(update.coord.y()) * static_cast<size_t>(map_size.width())
            + static_cast<size_t>(update.coord.x());
        map[offset] = update.tileIndex;
    }
}

} // namespace

class TestMaterialsTerrainsAndTools : public QObject {
    Q_OBJECT

private slots:
    void testTileStampAndMemory();
    void testBresenhamLineAndRectPoints();
    void testMaterialPaletteAndExport();
    void testTerrainSetEdge4AndCorner4();
    void testPixelBrushFloodFillReflectSwapPens();
    void testSwapCharsTilesAndInsertDeleteCharSlot();
    void testMapBatchPaintTransformsCropAndFindUsages();
    void testProjectV6PersistenceMtnmAndTrrn();
    void testCorner4ErasePreservesUntaggedNeighbors();
    void testWave3PaintMapCellsCropAndTransformUndoRedo();
    void testCorner4MultiTerrainPartialMatchingNeverSubstitutesForeignTerrain();
    void testCorner4DeserializeStripsBaseTerrainAndCapsCoverage();
    void testTerrainPaintRespectsDomainIsolation();
};

void TestMaterialsTerrainsAndTools::testTileStampAndMemory()
{
    const vchar64::TileStamp single = vchar64::TileStamp::fromSingleTile(42U);
    QVERIFY(single.isValid());
    QVERIFY(!single.isMultiTile());
    QCOMPARE(single.tileAtWrapped(0, 0), static_cast<uint16_t>(42U));
    QCOMPARE(single.tileAtWrapped(-3, 7), static_cast<uint16_t>(42U));
    QVERIFY(!single.colorAtWrapped(0, 0).has_value());
    QVERIFY(!single.screenColorAtWrapped(0, 0).has_value());

    vchar64::TileStamp multi;
    multi.width = 2;
    multi.height = 2;
    multi.tiles = { 10U, 20U, 30U, 40U };
    multi.colors = { 1U, 2U, 3U, 4U };
    multi.screenColors = { 0x12U, 0x34U, 0x56U, 0x78U };
    QVERIFY(multi.isValid());
    QVERIFY(multi.isMultiTile());
    QCOMPARE(multi.tileAtWrapped(0, 0), static_cast<uint16_t>(10U));
    QCOMPARE(multi.tileAtWrapped(1, 0), static_cast<uint16_t>(20U));
    QCOMPARE(multi.tileAtWrapped(-1, -1), static_cast<uint16_t>(40U));
    QCOMPARE(multi.colorAtWrapped(1, 1).value_or(0xFFU), static_cast<uint8_t>(4U));
    QCOMPARE(multi.screenColorAtWrapped(0, 1).value_or(0xFFU), static_cast<uint8_t>(0x56U));

    const size_t random_index = multi.pickRandomCellIndex(12345U);
    QVERIFY(random_index < multi.tiles.size());
    QCOMPARE(multi.pickRandomCellIndex(12345U), random_index);

    multi.clampTiles(25);
    QCOMPARE(multi.tiles[0], static_cast<uint16_t>(10U));
    QCOMPARE(multi.tiles[1], static_cast<uint16_t>(20U));
    QCOMPARE(multi.tiles[2], static_cast<uint16_t>(24U));
    QCOMPARE(multi.tiles[3], static_cast<uint16_t>(24U));

    vchar64::StampMemory memory;
    QVERIFY(!memory.hasSlot(0));
    QVERIFY(!memory.hasSlot(9));
    QVERIFY(memory.recall(0) == nullptr);

    memory.store(3, multi);
    QVERIFY(memory.hasSlot(3));
    const vchar64::TileStamp* recalled = memory.recall(3);
    QVERIFY(recalled != nullptr);
    QCOMPARE(*recalled, multi);

    memory.store(-1, single);
    memory.store(9, single);
    QVERIFY(!memory.hasSlot(-1));
    QVERIFY(!memory.hasSlot(9));

    memory.clearAll();
    QVERIFY(!memory.hasSlot(3));
}

void TestMaterialsTerrainsAndTools::testBresenhamLineAndRectPoints()
{
    const std::vector<QPoint> single = vchar64::ComputeBresenhamLine(QPoint(3, 4), QPoint(3, 4));
    QCOMPARE(single.size(), static_cast<size_t>(1U));
    QCOMPARE(single[0], QPoint(3, 4));

    const std::vector<QPoint> diagonal = vchar64::ComputeBresenhamLine(QPoint(0, 0), QPoint(4, 4));
    QCOMPARE(diagonal.size(), static_cast<size_t>(5U));
    QCOMPARE(diagonal.front(), QPoint(0, 0));
    QCOMPARE(diagonal.back(), QPoint(4, 4));

    const std::vector<QPoint> reverse_shallow = vchar64::ComputeBresenhamLine(QPoint(6, 2), QPoint(1, 0));
    QCOMPARE(reverse_shallow.front(), QPoint(6, 2));
    QCOMPARE(reverse_shallow.back(), QPoint(1, 0));
    for (size_t i = 1U; i < reverse_shallow.size(); ++i) {
        const QPoint delta = reverse_shallow[i] - reverse_shallow[i - 1U];
        QVERIFY(std::abs(delta.x()) <= 1);
        QVERIFY(std::abs(delta.y()) <= 1);
    }

    const std::vector<QPoint> filled = vchar64::ComputeRectPoints(QRect(1, 2, 4, 3), true);
    QCOMPARE(filled.size(), static_cast<size_t>(12U));

    const std::vector<QPoint> outline = vchar64::ComputeRectPoints(QRect(1, 2, 4, 3), false);
    QCOMPARE(outline.size(), static_cast<size_t>(10U));
    for (const QPoint& point : outline) {
        QVERIFY(point.x() == 1 || point.x() == 4 || point.y() == 2 || point.y() == 4);
    }

    const std::vector<QPoint> tiny_outline = vchar64::ComputeRectPoints(QRect(5, 5, 1, 1), false);
    QCOMPARE(tiny_outline.size(), static_cast<size_t>(1U));
    QCOMPARE(tiny_outline[0], QPoint(5, 5));
}

void TestMaterialsTerrainsAndTools::testMaterialPaletteAndExport()
{
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    QVERIFY(palette.isDefault());
    QVERIFY(palette.hasAnyNamedMaterial());
    QCOMPARE(palette.colorForId(0).alpha(), 0);
    QCOMPARE(palette.nameForId(1), QStringLiteral("Solid"));
    QCOMPARE(palette.macroIdentifier(1), QStringLiteral("MAT_SOLID"));

    palette.entries[2].name = vchar64::MaterialPalette::sanitizeName(QStringLiteral("  One-Way!  "));
    palette.entries[6].name = vchar64::MaterialPalette::sanitizeName(QStringLiteral("2x Boost"));
    palette.entries[7].name = QStringLiteral("Solid"); // Intentional duplicate to verify disambiguation.
    palette.entries[6].color = QColor(12, 34, 56, 200);
    QVERIFY(!palette.isDefault());
    QCOMPARE(palette.macroIdentifier(2), QStringLiteral("MAT_ONE_WAY"));
    QCOMPARE(palette.macroIdentifier(6), QStringLiteral("MAT_2X_BOOST"));

    const QByteArray payload = palette.serializeChunk();
    QVERIFY(!payload.isEmpty());

    vchar64::MaterialPalette decoded;
    QVERIFY(vchar64::MaterialPalette::deserializeChunk(payload, &decoded));
    QCOMPARE(decoded, palette);

    // Truncated / bad-version payloads must fail cleanly.
    vchar64::MaterialPalette scratch;
    QVERIFY(!vchar64::MaterialPalette::deserializeChunk(QByteArray(), &scratch));
    QVERIFY(!vchar64::MaterialPalette::deserializeChunk(payload.left(payload.size() - 3), &scratch));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    static constexpr std::array<uint8_t, 4> kMaterials = { 0U, 1U, 2U, 7U };
    const QString asm_path = temp_dir.filePath(QStringLiteral("level-materials.s"));
    const vchar64::Result<qint64> asm_result = StateExport::saveMaterialsAsm(
        asm_path,
        kMaterials.data(),
        kMaterials.size(),
        palette,
        QStringLiteral("level_materials"));
    QVERIFY(asm_result.isOk());
    const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
    QVERIFY(asm_text.contains(QStringLiteral("MAT_SOLID = $01")));
    QVERIFY(asm_text.contains(QStringLiteral("MAT_ONE_WAY = $02")));
    QVERIFY(asm_text.contains(QStringLiteral("MAT_2X_BOOST = $06")));
    QVERIFY(asm_text.contains(QStringLiteral("MAT_SOLID_7 = $07")));
    QVERIFY(asm_text.contains(QStringLiteral("level_materials\n")));

    const QString c_path = temp_dir.filePath(QStringLiteral("level-materials.c"));
    const vchar64::Result<qint64> c_result = StateExport::saveMaterialsC(
        c_path,
        kMaterials.data(),
        kMaterials.size(),
        palette,
        QStringLiteral("level_materials"));
    QVERIFY(c_result.isOk());
    const QString c_text = QString::fromUtf8(ReadWholeFile(c_path));
    QVERIFY(c_text.contains(QStringLiteral("#define MAT_SOLID 1U")));
    QVERIFY(c_text.contains(QStringLiteral("#define MAT_ONE_WAY 2U")));
    QVERIFY(c_text.contains(QStringLiteral("#define MAT_2X_BOOST 6U")));
    QVERIFY(c_text.contains(QStringLiteral("#define MAT_SOLID_7 7U")));
    QVERIFY(c_text.contains(QStringLiteral("const uint8_t level_materials[4]")));
    VerifyC17SyntaxWithHostCompiler(FindC17Compiler(), c_path);
}

void TestMaterialsTerrainsAndTools::testTerrainSetEdge4AndCorner4()
{
    const QSize map_size(6, 5);
    constexpr uint16_t kBaseTile = 16U;
    constexpr uint16_t kEmptyTile = 0U;

    // 1. Full 16-pattern kEdge4 connectivity + neighbor updates + erase.
    vchar64::TerrainSet edge_set = MakeFullEdge4TerrainSet(kBaseTile, kEmptyTile);
    QCOMPARE(edge_set.coveredPatternCount(1U), 16);

    std::vector<uint16_t> map(static_cast<size_t>(map_size.width() * map_size.height()), kEmptyTile);
    const std::vector<vchar64::TerrainCellUpdate> step1 = vchar64::ComputeTerrainPaintUpdates(
        map, map_size, 64, edge_set, QPoint(2, 2), 1U, false);
    ApplyTerrainUpdates(map, map_size, step1);
    QCOMPARE(map[2U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 0U)); // Isolated.

    const std::vector<vchar64::TerrainCellUpdate> step2 = vchar64::ComputeTerrainPaintUpdates(
        map, map_size, 64, edge_set, QPoint(3, 2), 1U, false);
    ApplyTerrainUpdates(map, map_size, step2);
    QCOMPARE(map[2U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 2U)); // East bit (bit 1).
    QCOMPARE(map[2U * 6U + 3U], static_cast<uint16_t>(kBaseTile + 8U)); // West bit (bit 3).

    const std::vector<vchar64::TerrainCellUpdate> step3 = vchar64::ComputeTerrainPaintUpdates(
        map, map_size, 64, edge_set, QPoint(2, 3), 1U, false);
    ApplyTerrainUpdates(map, map_size, step3);
    QCOMPARE(map[2U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 6U)); // E|S (2 | 4).
    QCOMPARE(map[3U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 1U)); // North bit (bit 0).

    const std::vector<vchar64::TerrainCellUpdate> step4 = vchar64::ComputeTerrainPaintUpdates(
        map, map_size, 64, edge_set, QPoint(2, 2), 1U, true);
    ApplyTerrainUpdates(map, map_size, step4);
    QCOMPARE(map[2U * 6U + 2U], kEmptyTile);
    QCOMPARE(map[2U * 6U + 3U], static_cast<uint16_t>(kBaseTile + 0U));
    QCOMPARE(map[3U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 0U));

    // 2. Partial-set nearest-Hamming fallback (only isolated=0 and full=15 defined).
    vchar64::TerrainSet partial_set;
    partial_set.name = QStringLiteral("Partial");
    partial_set.matchType = vchar64::TerrainMatchType::kEdge4;
    partial_set.emptyTile = 0U;
    partial_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Brick"), QColor(200, 80, 80) });
    partial_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } };
    partial_set.tileMasks[11U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
    QCOMPARE(partial_set.coveredPatternCount(1U), 2);

    std::vector<uint16_t> partial_map(static_cast<size_t>(map_size.width() * map_size.height()), 0U);
    partial_map[1U * 6U + 2U] = 10U; // N
    partial_map[2U * 6U + 3U] = 10U; // E
    partial_map[3U * 6U + 2U] = 10U; // S -> desired center mask has 3 bits set, closest to 15 (dist 1 vs dist 3).
    const std::vector<vchar64::TerrainCellUpdate> partial_updates = vchar64::ComputeTerrainPaintUpdates(
        partial_map, map_size, 64, partial_set, QPoint(2, 2), 1U, false);
    ApplyTerrainUpdates(partial_map, map_size, partial_updates);
    QCOMPARE(partial_map[2U * 6U + 2U], static_cast<uint16_t>(11U));

    // 3. Full 16-tile kCorner4 Wang painting and erasing.
    vchar64::TerrainSet corner_set = MakeFullCorner4TerrainSet(kBaseTile, kEmptyTile);
    std::vector<uint16_t> wang_map(static_cast<size_t>(map_size.width() * map_size.height()), kEmptyTile);
    const std::vector<vchar64::TerrainCellUpdate> wang_paint = vchar64::ComputeTerrainPaintUpdates(
        wang_map, map_size, 64, corner_set, QPoint(2, 2), 1U, false);
    ApplyTerrainUpdates(wang_map, map_size, wang_paint);
    // Center has all 4 corners = 15; NW neighbor (1,1) gets its SE corner (bit 3 = 8);
    // N neighbor (2,1) gets SW+SE (bit 2 | bit 3 = 12).
    QCOMPARE(wang_map[2U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 15U));
    QCOMPARE(wang_map[1U * 6U + 1U], static_cast<uint16_t>(kBaseTile + 8U));
    QCOMPARE(wang_map[1U * 6U + 2U], static_cast<uint16_t>(kBaseTile + 12U));

    const std::vector<vchar64::TerrainCellUpdate> wang_erase = vchar64::ComputeTerrainPaintUpdates(
        wang_map, map_size, 64, corner_set, QPoint(2, 2), 1U, true);
    ApplyTerrainUpdates(wang_map, map_size, wang_erase);
    QCOMPARE(wang_map[2U * 6U + 2U], kEmptyTile);
    QCOMPARE(wang_map[1U * 6U + 1U], kEmptyTile);
    QCOMPARE(wang_map[1U * 6U + 2U], kEmptyTile);

    // 4. Swap, remap, clamp, and "TRRN" round-trip serialization.
    edge_set.swapTileIndices(kBaseTile, static_cast<uint16_t>(kBaseTile + 1U));
    QCOMPARE(edge_set.tileMasks[kBaseTile].edgeBitmask(), static_cast<uint8_t>(1U));
    QCOMPARE(edge_set.tileMasks[static_cast<uint16_t>(kBaseTile + 1U)].edgeBitmask(), static_cast<uint8_t>(0U));
    edge_set.swapTileIndices(kBaseTile, static_cast<uint16_t>(kBaseTile + 1U));

    const std::vector<vchar64::TerrainSet> sets_out { edge_set, corner_set };
    const QByteArray payload = vchar64::SerializeTerrainSetsChunk(sets_out);
    QVERIFY(!payload.isEmpty());

    std::vector<vchar64::TerrainSet> sets_in;
    QVERIFY(vchar64::DeserializeTerrainSetsChunk(payload, 64, &sets_in));
    QCOMPARE(sets_in, sets_out);

    std::vector<vchar64::TerrainSet> bad_sets;
    QVERIFY(!vchar64::DeserializeTerrainSetsChunk(QByteArray(), 64, &bad_sets));
    QVERIFY(!vchar64::DeserializeTerrainSetsChunk(payload.left(payload.size() - 4), 64, &bad_sets));
}

void TestMaterialsTerrainsAndTools::testPixelBrushFloodFillReflectSwapPens()
{
    State state;
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    state.setTileIndex(0);
    state.tileClear(0);
    state.getUndoStack()->clear();

    // 1. 2x2 brush multi-point paint + drag merge + undo/redo.
    state.tilePaintPixels(
        0,
        QList<QPoint> { QPoint(0, 0), QPoint(1, 0), QPoint(0, 1), QPoint(1, 1) },
        State::PEN_FOREGROUND,
        false);
    state.tilePaintPixels(
        0,
        QList<QPoint> { QPoint(2, 0), QPoint(3, 0), QPoint(2, 1), QPoint(3, 1) },
        State::PEN_FOREGROUND,
        true);
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.getCharsetBuffer()[0], static_cast<uint8_t>(0xF0U));
    QCOMPARE(state.getCharsetBuffer()[1], static_cast<uint8_t>(0xF0U));

    state.undo();
    QCOMPARE(state.getCharsetBuffer()[0], static_cast<uint8_t>(0x00U));
    state.redo();
    QCOMPARE(state.getCharsetBuffer()[0], static_cast<uint8_t>(0xF0U));

    // 2. Hi-Res 4-connected flood fill inside a closed hollow box.
    state.tileClear(1);
    // Draw a 5x5 hollow square at x in [1..5], y in [1..5]:
    // row 1: 0b01111100 = 0x7C
    // rows 2..4: 0b01000100 = 0x44
    // row 5: 0b01111100 = 0x7C
    QList<QPoint> border_points;
    for (int x = 1; x <= 5; ++x) {
        border_points.append(QPoint(x, 1));
        border_points.append(QPoint(x, 5));
    }
    for (int y = 2; y <= 4; ++y) {
        border_points.append(QPoint(1, y));
        border_points.append(QPoint(5, y));
    }
    state.tilePaintPixels(1, border_points, State::PEN_FOREGROUND, false);
    const int stack_before_fill = state.getUndoStack()->count();

    state.tileFloodFill(1, QPoint(3, 3), State::PEN_FOREGROUND);
    QCOMPARE(state.getUndoStack()->count(), stack_before_fill + 1);
    // Interior rows 2..4 become 0x7C; exterior row 0 stays 0x00.
    QCOMPARE(state.getCharsetBuffer()[8U + 0U], static_cast<uint8_t>(0x00U));
    QCOMPARE(state.getCharsetBuffer()[8U + 2U], static_cast<uint8_t>(0x7CU));
    QCOMPARE(state.getCharsetBuffer()[8U + 3U], static_cast<uint8_t>(0x7CU));
    QCOMPARE(state.getCharsetBuffer()[8U + 4U], static_cast<uint8_t>(0x7CU));
    QCOMPARE(state.getCharsetBuffer()[8U + 6U], static_cast<uint8_t>(0x00U));

    // Flood filling with the same pen is a no-op (no extra undo step).
    state.tileFloodFill(1, QPoint(3, 3), State::PEN_FOREGROUND);
    QCOMPARE(state.getUndoStack()->count(), stack_before_fill + 1);

    state.undo();
    QCOMPARE(state.getCharsetBuffer()[8U + 3U], static_cast<uint8_t>(0x44U));
    state.redo();
    QCOMPARE(state.getCharsetBuffer()[8U + 3U], static_cast<uint8_t>(0x7CU));

    // 3. Hi-Res Reflect Horizontally & Vertically (left->right and top->bottom symmetric mirror) + undo/redo.
    state.tileClear(2);
    // Put pixel at (0, 0) (bit 7 = 0x80) and (1, 2) (bit 6 = 0x40).
    state.tilePaintPixels(2, QList<QPoint> { QPoint(0, 0), QPoint(1, 2) }, State::PEN_FOREGROUND, false);
    state.tileReflectHorizontally(2);
    QCOMPARE(state.getCharsetBuffer()[16U + 0U], static_cast<uint8_t>(0x81U)); // Left x=0 mirrored to x=7.
    QCOMPARE(state.getCharsetBuffer()[16U + 2U], static_cast<uint8_t>(0x42U)); // Left x=1 mirrored to x=6.

    state.tileReflectVertically(2);
    QCOMPARE(state.getCharsetBuffer()[16U + 0U], static_cast<uint8_t>(0x81U)); // Row 0 kept.
    QCOMPARE(state.getCharsetBuffer()[16U + 7U], static_cast<uint8_t>(0x81U)); // Row 0 mirrored to Row 7.
    QCOMPARE(state.getCharsetBuffer()[16U + 5U], static_cast<uint8_t>(0x42U)); // Row 2 mirrored to Row 5.

    state.undo();
    QCOMPARE(state.getCharsetBuffer()[16U + 7U], static_cast<uint8_t>(0x00U));
    QCOMPARE(state.getCharsetBuffer()[16U + 0U], static_cast<uint8_t>(0x81U));
    state.undo();
    QCOMPARE(state.getCharsetBuffer()[16U + 0U], static_cast<uint8_t>(0x80U));

    // 4. Multicolor 2bpp: Reflect H, Flood Fill, and Swap Pens.
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    state.setColorForPen(State::PEN_FOREGROUND, 10); // Bit 3 set -> multicolor char.
    state.tileClear(3);
    // Paint pixel pair 0 (x=0..1, y=0) with PEN_MULTICOLOR1 (bits 01 -> 0x40),
    // pair 1 (x=2..3, y=0) with PEN_MULTICOLOR2 (bits 10 -> 0x20),
    // pair 2 (x=4..5, y=0) with PEN_FOREGROUND (bits 11 -> 0x0C).
    state.tilePaintPixels(3, QList<QPoint> { QPoint(0, 0) }, State::PEN_MULTICOLOR1, false);
    state.tilePaintPixels(3, QList<QPoint> { QPoint(2, 0) }, State::PEN_MULTICOLOR2, false);
    state.tilePaintPixels(3, QList<QPoint> { QPoint(4, 0) }, State::PEN_FOREGROUND, false);
    // Byte 0 should be 01 10 11 00 = 0x6C.
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0x6CU));

    // Reflect Horizontally in 2bpp mirrors left half pairs (01 10) to right half (10 01): 01 10 10 01 = 0x69.
    state.tileReflectHorizontally(3);
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0x69U));
    state.undo();
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0x6CU));

    // Swap PEN_MULTICOLOR1 (01) <-> PEN_FOREGROUND (11): 01 10 11 00 -> 11 10 01 00 = 0xE4.
    state.tileSwapPens(3, State::PEN_MULTICOLOR1, State::PEN_FOREGROUND);
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0xE4U));
    state.undo();
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0x6CU));
    state.redo();
    QCOMPARE(state.getCharsetBuffer()[24U + 0U], static_cast<uint8_t>(0xE4U));
}

void TestMaterialsTerrainsAndTools::testSwapCharsTilesAndInsertDeleteCharSlot()
{
    State state;
    State::TileProperties tile_properties;
    tile_properties.size = QSize(2, 2);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    tile_properties.tileCount = 8;
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    state.setTileProperties(tile_properties);
    state.setMapSize(QSize(4, 4));
    state.mapAdd();
    state.setMapIndex(0);

    // Paint distinctive patterns in char 2 and char 5 and assign materials & colors.
    state.tileClear(0);
    state.setTileCharIndex(0, 0, 0, 2, false);
    state.setTileCharIndex(0, 1, 0, 5, false);
    state.setTileCharIndex(1, 0, 0, 5, false);
    state.setCharMaterial(2, 3);
    state.setCharMaterial(5, 9);
    state.setCharColorDirect(2, 4U);
    state.setCharColorDirect(5, 7U);

    // Write distinct bytes to char 2 and char 5 via tile 0 pixel painting.
    state.tilePaintPixels(0, QList<QPoint> { QPoint(0, 0) }, State::PEN_FOREGROUND, false); // Char 2 top-left.
    state.tilePaintPixels(0, QList<QPoint> { QPoint(15, 7) }, State::PEN_FOREGROUND, false); // Char 5 bottom-right.
    const uint8_t char2_byte0 = state.getCharsetBuffer()[2U * 8U];
    const uint8_t char5_byte7 = state.getCharsetBuffer()[5U * 8U + 7U];
    QVERIFY(char2_byte0 != 0U);
    QVERIFY(char5_byte7 != 0U);

    // 1. Reference-auto-corrected swapChars(2, 5): tile visual references swap so tile 0 looks identical!
    state.swapChars(2, 5);
    QCOMPARE(state.getCharsetBuffer()[5U * 8U], char2_byte0);
    QCOMPARE(state.getCharsetBuffer()[2U * 8U + 7U], char5_byte7);
    QCOMPARE(state.getCharMaterial(5), static_cast<uint8_t>(3U));
    QCOMPARE(state.getCharMaterial(2), static_cast<uint8_t>(9U));
    QCOMPARE(state.getColorForPenForChar(State::PEN_FOREGROUND, 5), 4);
    QCOMPARE(state.getColorForPenForChar(State::PEN_FOREGROUND, 2), 7);
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 5);
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 2);
    QCOMPARE(state.getTileCharIndex(1, 0, 0), 2);

    state.undo();
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 2);
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 5);
    QCOMPARE(state.getCharMaterial(2), static_cast<uint8_t>(3U));
    QCOMPARE(state.getCharMaterial(5), static_cast<uint8_t>(9U));

    // 2. Reference-auto-corrected swapTiles(1, 3): updates tile table, tags, names, all maps, and terrain sets.
    state.setTileTag(1, 2);
    state.setTileTag(3, 6);
    state.setTileName(1, QStringLiteral("Floor"));
    state.setTileName(3, QStringLiteral("Spikes"));
    state.mapPaint(QPoint(1, 1), 1, false);
    state.setMapIndex(1);
    state.mapPaint(QPoint(2, 2), 3, false);
    state.setMapIndex(0);

    vchar64::TerrainSet terrain_set = MakeFullEdge4TerrainSet(1U, 0U);
    state.setTerrainSets(std::vector<vchar64::TerrainSet> { terrain_set });

    const int tile1_char0 = state.getTileCharIndex(1, 0, 0);
    const int tile3_char0 = state.getTileCharIndex(3, 0, 0);

    state.swapTiles(1, 3);
    QCOMPARE(state.getTileCharIndex(1, 0, 0), tile3_char0);
    QCOMPARE(state.getTileCharIndex(3, 0, 0), tile1_char0);
    QCOMPARE(state.getTileTag(1), static_cast<uint8_t>(6U));
    QCOMPARE(state.getTileTag(3), static_cast<uint8_t>(2U));
    QCOMPARE(state.getTileName(1), QStringLiteral("Spikes"));
    QCOMPARE(state.getTileName(3), QStringLiteral("Floor"));
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 3);
    state.setMapIndex(1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 2)), 1);
    state.setMapIndex(0);
    // TerrainSet mask for tile 1 (bitmask 0) moved to tile 3 and vice versa.
    QCOMPARE(state.terrainSets()[0].tileMasks.at(3U).edgeBitmask(), static_cast<uint8_t>(0U));
    QCOMPARE(state.terrainSets()[0].tileMasks.at(1U).edgeBitmask(), static_cast<uint8_t>(2U));

    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 1);
    QCOMPARE(state.getTileName(1), QStringLiteral("Floor"));
    QCOMPARE(state.terrainSets()[0].tileMasks.at(1U).edgeBitmask(), static_cast<uint8_t>(0U));

    // 3. charInsertAt(2) & charDeleteAt(2): shifts charset + materials + tile references and round-trips via undo.
    state.charInsertAt(2);
    QCOMPARE(state.getCharsetBuffer()[2U * 8U], static_cast<uint8_t>(0x00U)); // Newly inserted blank slot.
    QCOMPARE(state.getCharsetBuffer()[3U * 8U], char2_byte0); // Former char 2 shifted to 3.
    QCOMPARE(state.getCharMaterial(3), static_cast<uint8_t>(3U));
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 3);
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 6);

    state.charDeleteAt(2);
    QCOMPARE(state.getCharsetBuffer()[2U * 8U], char2_byte0);
    QCOMPARE(state.getCharMaterial(2), static_cast<uint8_t>(3U));
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 2);
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 5);

    state.undo(); // Undo delete -> back to inserted state.
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 3);
    state.undo(); // Undo insert -> back to original state.
    QCOMPARE(state.getTileCharIndex(0, 0, 0), 2);
    QCOMPARE(state.getTileCharIndex(0, 1, 0), 5);
}

void TestMaterialsTerrainsAndTools::testMapBatchPaintTransformsCropAndFindUsages()
{
    State state;
    State::TileProperties tile_properties;
    tile_properties.size = QSize(1, 1);
    tile_properties.interleaved = 1;
    tile_properties.layoutMode = State::TILE_LAYOUT_FORMULA;
    tile_properties.tileCount = 0;
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state.setTileProperties(tile_properties);
    state.setMapSize(QSize(4, 3));
    state.mapAdd();
    state.setMapIndex(0);
    state.getUndoStack()->clear();

    // 1. Sparse batch paint with color plane + mergeable follow-up + undo/redo.
    std::vector<State::MapCellEdit> batch1;
    batch1.push_back(State::MapCellEdit { QPoint(0, 0), 1U, true, 2U, false, 0U });
    batch1.push_back(State::MapCellEdit { QPoint(1, 0), 2U, true, 3U, false, 0U });
    batch1.push_back(State::MapCellEdit { QPoint(2, 0), 3U, true, 4U, false, 0U });
    batch1.push_back(State::MapCellEdit { QPoint(3, 0), 4U, true, 5U, false, 0U });
    state.mapPaintCells(batch1, false, QStringLiteral("Stamp"));

    std::vector<State::MapCellEdit> batch2;
    batch2.push_back(State::MapCellEdit { QPoint(0, 1), 5U, true, 6U, false, 0U });
    batch2.push_back(State::MapCellEdit { QPoint(1, 1), 2U, true, 7U, false, 0U });
    state.mapPaintCells(batch2, true, QStringLiteral("Stamp"));
    QCOMPARE(state.getUndoStack()->count(), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(1, 0)), 3);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 7);

    // Also place tile 2 on Level 2 to test cross-map usage counting.
    state.setMapIndex(1);
    state.mapPaint(QPoint(0, 0), 2, false);
    state.setMapIndex(0);

    // 2. Find Tile & Char usages.
    const std::vector<QPoint> tile2_cells = state.findTileUsagesInMap(2);
    QCOMPARE(tile2_cells.size(), static_cast<size_t>(2U));
    QCOMPARE(state.countTileUsagesAcrossMaps(2), 3);

    const std::vector<QPoint> char2_cells = state.findCharUsagesInMap(2);
    QCOMPARE(char2_cells.size(), static_cast<size_t>(2U));
    QCOMPARE(state.countCharUsagesAcrossMaps(2), 3);

    // 3. Map Flip Horizontally (whole map) preserves parallel color plane.
    state.mapFlipHorizontally();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 5);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 1);
    QCOMPARE(state.getColorFromMap(QPoint(3, 0)), 2);
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);

    // 4. Map Flip Vertically on top-left 2x2 subregion only.
    state.mapFlipVertically(QRect(0, 0, 2, 2));
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 5);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 3); // Outside subregion, untouched.
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);

    // 5. Map Scroll Right (+1, 0) wrapping on row 0..2.
    state.mapScroll(QRect(), 1, 0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 1);
    QCOMPARE(state.getColorFromMap(QPoint(1, 0)), 2);
    state.undo();
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);

    // 6. Map Crop to QRect(1, 0, 2, 2) + undo/redo.
    state.mapCrop(QRect(1, 0, 2, 2));
    QCOMPARE(state.getMapSize(), QSize(2, 2));
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(0, 0)), 3);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 3);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 2);
    QCOMPARE(state.getColorFromMap(QPoint(0, 1)), 7);

    state.undo();
    QCOMPARE(state.getMapSize(), QSize(4, 3));
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(3, 0)), 4);

    state.redo();
    QCOMPARE(state.getMapSize(), QSize(2, 2));
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 2);
}

void TestMaterialsTerrainsAndTools::testProjectV6PersistenceMtnmAndTrrn()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Default project without custom MaterialPalette or TerrainSets writes v6 with no chunks.
    State default_state;
    const QString default_path = temp_dir.filePath(QStringLiteral("default.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(default_state, default_path).isOk());
    const QByteArray default_bytes = ReadWholeFile(default_path);
    QVERIFY(default_bytes.size() >= 48);
    QCOMPARE(static_cast<uint8_t>(default_bytes[5]), static_cast<uint8_t>(6U));
    QCOMPARE(static_cast<uint8_t>(default_bytes[45]), static_cast<uint8_t>(0U));

    // 2. Setting MaterialPalette and TerrainSets emits signals, supports undo/redo,
    //    upgrades project to v6 with "MTNM" & "TRRN", and reloads cleanly.
    State state;
    QSignalSpy material_spy(&state, &State::materialPaletteUpdated);
    QSignalSpy terrain_spy(&state, &State::terrainSetsUpdated);

    vchar64::MaterialPalette custom_palette = vchar64::MaterialPalette::makeDefault();
    custom_palette.entries[1].name = QStringLiteral("Wall");
    custom_palette.entries[4].name = QStringLiteral("Lava");
    custom_palette.entries[4].color = QColor(255, 64, 0, 220);
    state.setMaterialPalette(custom_palette);
    QCOMPARE(material_spy.count(), 1);
    QCOMPARE(state.materialPalette(), custom_palette);

    std::vector<vchar64::TerrainSet> custom_terrains {
        MakeFullEdge4TerrainSet(16U, 0U),
        MakeFullCorner4TerrainSet(32U, 0U),
    };
    state.setTerrainSets(custom_terrains);
    QCOMPARE(terrain_spy.count(), 1);
    QCOMPARE(state.terrainSets(), custom_terrains);

    // Undo and redo both setters.
    state.undo();
    QVERIFY(state.terrainSets().empty());
    state.redo();
    QCOMPARE(state.terrainSets(), custom_terrains);

    state.undo();
    state.undo();
    QVERIFY(state.materialPalette().isDefault());
    state.redo();
    state.redo();
    QCOMPARE(state.materialPalette(), custom_palette);
    QCOMPARE(state.terrainSets(), custom_terrains);

    const QString v6_path = temp_dir.filePath(QStringLiteral("tier1_v6.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, v6_path).isOk());
    const QByteArray v6_bytes = ReadWholeFile(v6_path);
    QVERIFY(v6_bytes.size() >= 6);
    QCOMPARE(static_cast<uint8_t>(v6_bytes[5]), static_cast<uint8_t>(6U));
    QVERIFY(v6_bytes.contains("MTNM"));
    QVERIFY(v6_bytes.contains("TRRN"));

    State reloaded;
    QVERIFY(StateImport::loadVChar64(reloaded, v6_path).isOk());
    QCOMPARE(reloaded.materialPalette(), custom_palette);
    QCOMPARE(reloaded.terrainSets(), custom_terrains);
}

void TestMaterialsTerrainsAndTools::testCorner4ErasePreservesUntaggedNeighbors()
{
    const vchar64::TerrainSet corner_set = MakeFullCorner4TerrainSet(16U, 0U);
    const QSize map_size(5, 5);
    std::vector<uint16_t> map(25U, 0U);

    // Fill 8 surrounding neighbors of (2, 2) with distinct untagged decorative tiles (100..107),
    // except east neighbor (3, 2) which has a tagged terrain corner touching (2, 2) (NW+SW = mask 5 -> tile 21).
    map[1U * 5U + 1U] = 100U; // NW
    map[1U * 5U + 2U] = 101U; // N
    map[1U * 5U + 3U] = 102U; // NE
    map[2U * 5U + 1U] = 103U; // W
    map[2U * 5U + 2U] = 31U; // Center: full terrain (mask 15 -> 16 + 15)
    map[2U * 5U + 3U] = 21U; // E: tagged NW+SW touching center
    map[3U * 5U + 1U] = 104U; // SW
    map[3U * 5U + 2U] = 105U; // S
    map[3U * 5U + 3U] = 106U; // SE

    const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
        map,
        map_size,
        256,
        corner_set,
        QPoint(2, 2),
        1U,
        /*erase=*/true);
    ApplyTerrainUpdates(map, map_size, updates);

    // Center and tagged touching East neighbor are cleared to emptyTile (0).
    QCOMPARE(map[2U * 5U + 2U], uint16_t { 0U });
    QCOMPARE(map[2U * 5U + 3U], uint16_t { 0U });

    // All 7 unrelated untagged decorative neighbors MUST be preserved intact!
    QCOMPARE(map[1U * 5U + 1U], uint16_t { 100U });
    QCOMPARE(map[1U * 5U + 2U], uint16_t { 101U });
    QCOMPARE(map[1U * 5U + 3U], uint16_t { 102U });
    QCOMPARE(map[2U * 5U + 1U], uint16_t { 103U });
    QCOMPARE(map[3U * 5U + 1U], uint16_t { 104U });
    QCOMPARE(map[3U * 5U + 2U], uint16_t { 105U });
    QCOMPARE(map[3U * 5U + 3U], uint16_t { 106U });
}

void TestMaterialsTerrainsAndTools::testWave3PaintMapCellsCropAndTransformUndoRedo()
{
    // 1. PaintMapCellsCommand::undo() / redo(): merged self-overlapping cells + cross-map switch.
    {
        State state;
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        state.setMapSize(QSize(4, 3));
        state.mapAdd();
        state.setMapIndex(0);
        state.mapPaintCells(
            {
                State::MapCellEdit { QPoint(1, 0), 11U, true, 2U, false, 0U },
                State::MapCellEdit { QPoint(2, 1), 12U, true, 4U, false, 0U },
            },
            false,
            QStringLiteral("Seed"));
        state.getUndoStack()->clear();

        const int orig_tile_0_0 = state.getTileIndexFromMap(0, QPoint(0, 0));
        QVERIFY(orig_tile_0_0 != 22);

        std::vector<State::MapCellEdit> batch1;
        batch1.push_back(State::MapCellEdit { QPoint(1, 0), 21U, true, 5U, false, 0U });
        batch1.push_back(State::MapCellEdit { QPoint(0, 0), 22U, true, 6U, false, 0U });
        state.mapPaintCells(batch1, false, QStringLiteral("Stamp"));

        // Batch 2 overlaps (1, 0) from batch 1 and touches a new cell (2, 1).
        std::vector<State::MapCellEdit> batch2;
        batch2.push_back(State::MapCellEdit { QPoint(1, 0), 31U, true, 7U, false, 0U });
        batch2.push_back(State::MapCellEdit { QPoint(2, 1), 32U, true, 8U, false, 0U });
        state.mapPaintCells(batch2, true, QStringLiteral("Stamp"));

        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 0)), 31);
        QCOMPARE(state.getColorFromMap(0, QPoint(1, 0)), 7);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 32);
        QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), 8);

        // Switch to Map 1 before undo: undo must restore Map 0's ORIGINAL pre-batch-1 state.
        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), orig_tile_0_0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 0)), 11);
        QCOMPARE(state.getColorFromMap(0, QPoint(1, 0)), 2);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 12);
        QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), 4);

        // Switch to Map 1 again before redo: redo must restore batch 2's final state on Map 0.
        state.setMapIndex(1);
        state.redo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 22);
        QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 6);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 0)), 31);
        QCOMPARE(state.getColorFromMap(0, QPoint(1, 0)), 7);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 32);
        QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), 8);
    }

    // 2. PaintMapCellsCommand::undo() / redo() in Bitmap mode restores screenColor plane.
    {
        State state;
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        state.setMapSize(QSize(4, 3));
        state.mapPaintCells(
            { State::MapCellEdit { QPoint(1, 1), 0U, true, 3U, true, 0x24U } },
            false,
            QStringLiteral("BmpSeed"));
        state.getUndoStack()->clear();

        std::vector<State::MapCellEdit> bmp_batch1;
        bmp_batch1.push_back(State::MapCellEdit { QPoint(1, 1), 5U, true, 9U, true, 0x5AU });
        state.mapPaintCells(bmp_batch1, false, QStringLiteral("BmpStamp"));

        std::vector<State::MapCellEdit> bmp_batch2;
        bmp_batch2.push_back(State::MapCellEdit { QPoint(1, 1), 6U, true, 10U, true, 0x7CU });
        state.mapPaintCells(bmp_batch2, true, QStringLiteral("BmpStamp"));
        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), uint8_t { 0x7CU });

        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 0);
        QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 3);
        QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), uint8_t { 0x24U });

        state.redo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 6);
        QCOMPARE(state.getColorFromMap(QPoint(1, 1)), 10);
        QCOMPARE(state.getScreenColorFromMap(QPoint(1, 1)), uint8_t { 0x7CU });
    }

    // 3. Heterogeneous multi-map CropMapCommand & TransformMapRegionCommand cross-map undo/redo.
    {
        State state;
        state.setMapSize(QSize(6, 4));
        state.mapPaint(QPoint(1, 1), 13, false);
        state.mapPaint(QPoint(3, 2), 14, false);
        state.mapAdd();
        state.setActiveMapSize(QSize(8, 5));
        state.mapPaint(QPoint(7, 4), 29, false);
        state.setMapIndex(0);
        state.getUndoStack()->clear();

        // TransformMapRegionCommand (flip H + scroll) across map-tab switch.
        state.mapFlipHorizontally(QRect(1, 1, 3, 2));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 1)), 13);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 2)), 14);
        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), 13);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 2)), 14);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(7, 4)), 29);
        state.setMapIndex(1);
        state.redo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(3, 1)), 13);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 2)), 14);
        state.undo();

        // CropMapCommand on heterogeneous Map 0 across map-tab switch.
        state.mapCrop(QRect(1, 1, 3, 2));
        QCOMPARE(state.getMapSize(0), QSize(3, 2));
        QCOMPARE(state.getMapSize(1), QSize(8, 5));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 13);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 14);

        state.setMapIndex(1);
        state.undo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(6, 4));
        QCOMPARE(state.getMapSize(1), QSize(8, 5));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), 13);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(7, 4)), 29);

        state.setMapIndex(1);
        state.redo();
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.getMapSize(0), QSize(3, 2));
        QCOMPARE(state.getMapSize(1), QSize(8, 5));
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), 13);
        QCOMPARE(state.getTileIndexFromMap(1, QPoint(7, 4)), 29);
    }
}

void TestMaterialsTerrainsAndTools::testCorner4MultiTerrainPartialMatchingNeverSubstitutesForeignTerrain()
{
    const QSize map_size(5, 5);
    vchar64::TerrainSet terrain_set = MakeFullCorner4TerrainSet(16U, 0U);
    terrain_set.terrains.push_back(vchar64::TerrainEntry {
        QStringLiteral("Water"),
        vchar64::TerrainSet::defaultTerrainColor(2) });

    // 1. Untagged Terrain 2 must never substitute any Terrain 1 tile.
    {
        const std::vector<uint16_t> empty_map(25U, 0U);
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            empty_map, map_size, 64, terrain_set, QPoint(2, 2), 2U, false);
        QVERIFY(updates.empty());
    }

    // 2. Partial Terrain 2 with lower-ID mixed Terrain 1+2 transition tiles:
    //    Terrain 2 strokes must prefer pure Terrain 2 tiles over mixed tiles
    //    carrying foreign Terrain 1 corners, and prefer missing corners over
    //    extra requested corners.
    terrain_set.tileMasks[5U] = vchar64::TerrainTileMask { 0U, { 1U, 1U, 2U, 2U } };
    terrain_set.tileMasks[6U] = vchar64::TerrainTileMask { 0U, { 0U, 0U, 1U, 2U } };
    terrain_set.tileMasks[40U] = vchar64::TerrainTileMask { 0U, { 2U, 2U, 2U, 2U } };
    terrain_set.tileMasks[41U] = vchar64::TerrainTileMask { 0U, { 2U, 0U, 0U, 0U } };

    {
        std::vector<uint16_t> map(25U, 0U);
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, terrain_set, QPoint(2, 2), 2U, false);
        QVERIFY(!updates.empty());
        ApplyTerrainUpdates(map, map_size, updates);

        // Exact matches for center {2,2,2,2} and SE neighbor {2,0,0,0}.
        QCOMPARE(map[2U * 5U + 2U], uint16_t { 40U });
        QCOMPARE(map[3U * 5U + 3U], uint16_t { 41U });
        // N neighbor {0,0,2,2} prefers tile 40 (2 extra Terrain 2 = 8) over lower-ID mixed tile 5 (2 foreign = 32).
        QCOMPARE(map[1U * 5U + 2U], uint16_t { 40U });
        // NW neighbor {0,0,0,2} prefers tile 40 (3 extra Terrain 2 = 12) over lower-ID mixed tile 6 (1 foreign = 16).
        QCOMPARE(map[1U * 5U + 1U], uint16_t { 40U });
        // S neighbor {2,2,0,0} and E neighbor {2,0,2,0} prefer tile 41 (1 missing = 1) over tile 40 (2 extra = 8).
        QCOMPARE(map[3U * 5U + 2U], uint16_t { 41U });
        QCOMPARE(map[2U * 5U + 3U], uint16_t { 41U });

        // Every touched cell in the 3x3 neighborhood uses only Terrain 2 tiles (40 or 41).
        for (int y = 1; y <= 3; ++y) {
            for (int x = 1; x <= 3; ++x) {
                const uint16_t placed = map[static_cast<size_t>(y) * 5U + static_cast<size_t>(x)];
                QVERIFY2(
                    placed == 40U || placed == 41U,
                    qPrintable(QStringLiteral("Unexpected foreign tile %1 at (%2,%3)").arg(placed).arg(x).arg(y)));
            }
        }
    }

    // 3. Single-terrain partial Wang matching still resolves cleanly.
    {
        vchar64::TerrainSet partial_single;
        partial_single.name = QStringLiteral("PartialSingle");
        partial_single.matchType = vchar64::TerrainMatchType::kCorner4;
        partial_single.emptyTile = 0U;
        partial_single.terrains.push_back(vchar64::TerrainEntry {
            QStringLiteral("Grass"),
            vchar64::TerrainSet::defaultTerrainColor(1) });
        partial_single.tileMasks[50U] = vchar64::TerrainTileMask { 0U, { 1U, 1U, 1U, 1U } };
        partial_single.tileMasks[51U] = vchar64::TerrainTileMask { 0U, { 1U, 1U, 0U, 0U } };

        std::vector<uint16_t> map(25U, 0U);
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, partial_single, QPoint(2, 2), 1U, false);
        ApplyTerrainUpdates(map, map_size, updates);

        QCOMPARE(map[2U * 5U + 2U], uint16_t { 50U }); // Center {1,1,1,1}.
        QCOMPARE(map[3U * 5U + 2U], uint16_t { 51U }); // S {1,1,0,0} exact.
        QCOMPARE(map[3U * 5U + 1U], uint16_t { 51U }); // SW {0,1,0,0}: 1 extra (4) beats 3 extra (12).
        QCOMPARE(map[3U * 5U + 3U], uint16_t { 51U }); // SE {1,0,0,0}: 1 extra (4) beats 3 extra (12).
        QCOMPARE(map[1U * 5U + 2U], uint16_t { 50U }); // N {0,0,1,1}: tile 51 has 0 nonzero matches, picks tile 50.
    }
}

void TestMaterialsTerrainsAndTools::testCorner4DeserializeStripsBaseTerrainAndCapsCoverage()
{
    vchar64::TerrainSet corner_set = MakeFullCorner4TerrainSet(16U, 3U);
    // Inject stray in-range baseTerrain (1 <= terrain_count) on an all-zero-corners
    // entry and on a valid corner entry.
    corner_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } };
    corner_set.tileMasks[17U].baseTerrain = 1U;

    // Even before round-trip deserialization, empty corner masks must not inflate coverage past 15.
    QCOMPARE(corner_set.coveredPatternCount(1U), 15);

    // Erasing in kCorner4 must use emptyTile (3) rather than an in-memory stray-baseTerrain entry (10).
    {
        std::vector<uint16_t> map(9U, 3U);
        map[1U * 3U + 1U] = 31U;
        const std::vector<vchar64::TerrainCellUpdate> erase_updates = vchar64::ComputeTerrainPaintUpdates(
            map, QSize(3, 3), 64, corner_set, QPoint(1, 1), 1U, true);
        ApplyTerrainUpdates(map, QSize(3, 3), erase_updates);
        QCOMPARE(map[1U * 3U + 1U], uint16_t { 3U });
    }

    const QByteArray payload = vchar64::SerializeTerrainSetsChunk(
        std::vector<vchar64::TerrainSet> { corner_set });
    std::vector<vchar64::TerrainSet> decoded;
    QVERIFY(vchar64::DeserializeTerrainSetsChunk(payload, 64, &decoded));
    QCOMPARE(decoded.size(), size_t { 1U });

    // The stray-baseTerrain-only entry must be dropped, and valid entries must have baseTerrain cleared to 0.
    QVERIFY(decoded[0].tileMasks.find(10U) == decoded[0].tileMasks.end());
    QVERIFY(decoded[0].tileMasks.find(17U) != decoded[0].tileMasks.end());
    QCOMPARE(decoded[0].tileMasks.at(17U).baseTerrain, uint8_t { 0U });
    QCOMPARE(decoded[0].tileMasks.at(17U).sides, (std::array<uint8_t, 4> { 1U, 0U, 0U, 0U }));
    QCOMPARE(decoded[0].coveredPatternCount(1U), 15);
}

void TestMaterialsTerrainsAndTools::testTerrainPaintRespectsDomainIsolation()
{
    const QSize map_size(6, 4);
    bool saw_out_of_bounds = false;
    const auto is_left_room = [&](QPoint coord) -> bool {
        if (coord.x() < 0 || coord.y() < 0 || coord.x() >= map_size.width() || coord.y() >= map_size.height()) {
            saw_out_of_bounds = true;
            return false;
        }
        return coord.x() < 3;
    };

    // 1. kEdge4 domain isolation across x=2 | x=3 seam.
    {
        const vchar64::TerrainSet edge_set = MakeFullEdge4TerrainSet(16U, 0U);
        std::vector<uint16_t> map(24U, 0U);
        map[1U * 6U + 1U] = 16U; // In-domain neighbor (1, 1).
        map[1U * 6U + 3U] = 16U; // Out-of-domain neighbor (3, 1) across seam.

        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, edge_set, QPoint(2, 1), 1U, false, is_left_room);
        QVERIFY(!saw_out_of_bounds);
        for (const vchar64::TerrainCellUpdate& update : updates) {
            QVERIFY(update.coord.x() < 3);
        }
        ApplyTerrainUpdates(map, map_size, updates);

        // (2, 1) connects West to (1, 1) only; (3, 1) is ignored and unmodified.
        QCOMPARE(map[1U * 6U + 1U], uint16_t { 16U + 2U });
        QCOMPARE(map[1U * 6U + 2U], uint16_t { 16U + 8U });
        QCOMPARE(map[1U * 6U + 3U], uint16_t { 16U });

        // Painting an out-of-domain center produces no updates.
        const std::vector<vchar64::TerrainCellUpdate> blocked = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, edge_set, QPoint(3, 1), 1U, false, is_left_room);
        QVERIFY(blocked.empty());

        // Painting on the map border (0, 0) must not pass out-of-bounds neighbors to the predicate.
        QVERIFY(!vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, edge_set, QPoint(0, 0), 1U, false, is_left_room)
                .empty());
        QVERIFY(!saw_out_of_bounds);
    }

    // 2. kCorner4 domain isolation across x=2 | x=3 seam (both paint and erase).
    {
        const vchar64::TerrainSet corner_set = MakeFullCorner4TerrainSet(16U, 0U);
        std::vector<uint16_t> map(24U, 0U);
        map[1U * 6U + 3U] = 31U; // Out-of-domain tagged Wang tile (3, 1).
        map[0U * 6U + 3U] = 28U; // Out-of-domain tagged Wang tile (3, 0).

        const std::vector<vchar64::TerrainCellUpdate> paint_updates = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, corner_set, QPoint(2, 1), 1U, false, is_left_room);
        QVERIFY(!saw_out_of_bounds);
        QVERIFY(!paint_updates.empty());
        for (const vchar64::TerrainCellUpdate& update : paint_updates) {
            QVERIFY(update.coord.x() < 3);
        }
        ApplyTerrainUpdates(map, map_size, paint_updates);

        QCOMPARE(map[1U * 6U + 2U], uint16_t { 31U }); // Center (2, 1).
        QCOMPARE(map[1U * 6U + 1U], uint16_t { 16U + 10U }); // W neighbor NE|SE.
        QCOMPARE(map[0U * 6U + 2U], uint16_t { 16U + 12U }); // N neighbor SW|SE.
        QCOMPARE(map[1U * 6U + 3U], uint16_t { 31U }); // Out-of-domain untouched.
        QCOMPARE(map[0U * 6U + 3U], uint16_t { 28U }); // Out-of-domain untouched.
        QCOMPARE(map[2U * 6U + 3U], uint16_t { 0U }); // Out-of-domain untouched.

        const std::vector<vchar64::TerrainCellUpdate> erase_updates = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, corner_set, QPoint(2, 1), 1U, true, is_left_room);
        for (const vchar64::TerrainCellUpdate& update : erase_updates) {
            QVERIFY(update.coord.x() < 3);
        }
        ApplyTerrainUpdates(map, map_size, erase_updates);

        QCOMPARE(map[1U * 6U + 2U], uint16_t { 0U });
        QCOMPARE(map[1U * 6U + 1U], uint16_t { 0U });
        QCOMPARE(map[0U * 6U + 2U], uint16_t { 0U });
        QCOMPARE(map[1U * 6U + 3U], uint16_t { 31U });
        QCOMPARE(map[0U * 6U + 3U], uint16_t { 28U });

        const std::vector<vchar64::TerrainCellUpdate> blocked = vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, corner_set, QPoint(3, 1), 1U, false, is_left_room);
        QVERIFY(blocked.empty());

        // Painting on the map border (0, 0) must not pass out-of-bounds neighbors to the predicate.
        QVERIFY(!vchar64::ComputeTerrainPaintUpdates(
            map, map_size, 64, corner_set, QPoint(0, 0), 1U, false, is_left_room)
                .empty());
        QVERIFY(!saw_out_of_bounds);
    }
}

QTEST_GUILESS_MAIN(TestMaterialsTerrainsAndTools)
#include "tst_materials_terrains_and_tools.moc"
