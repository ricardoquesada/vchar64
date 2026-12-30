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

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QProcess>
#include <QRect>
#include <QScopeGuard>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/crtfilter.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/imageconverter.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::ReadWholeFile;

} // namespace

class TestEntitiesExportAndCli : public QObject {
    Q_OBJECT

private slots:
    void testAsmDialectsMapOrderAndRle();
    void testEntityLayerCommandsAndExports();
    void testVariableMapsColorOverridesRoomGridV6RoundTrip();
    void testSingleFileBundleAndDialectsExport();
    void testPetsciiImageConversion();
    void testLuminanceVplAndCrtFilter();
    void testHeadlessCliEndToEnd();
    void testHeadlessCliSectionsAllEcmFullAndBundleFailClosed();
    void testWave3EntityClampCrtNanVplWhitespaceAndCliOutputGuards();
    void testCliPerBankInfoJsonAndExportAllSections();
    void testCliInfoReportsAllV6Metadata();
    void testEntityLayerScrollRegionWrapsContainedZones();
    void testCliNoRleNoBundleAndEarlyArgumentValidation();
};

void TestEntitiesExportAndCli::testAsmDialectsMapOrderAndRle()
{
    using vchar64::AsmDialect;
    using vchar64::DecodeRle;
    using vchar64::EncodeRle;
    using vchar64::FormatAsmHexConst;
    using vchar64::FormatAsmLabel;
    using vchar64::GetAsmDialectSpec;
    using vchar64::MapExportOrder;
    using vchar64::ParseAsmDialectName;
    using vchar64::ReorderMapCells;

    AsmDialect parsed = AsmDialect::k64tass;
    QVERIFY(!ParseAsmDialectName(QStringLiteral("default"), &parsed));
    QVERIFY(!ParseAsmDialectName(QStringLiteral("generic"), &parsed));
    QVERIFY(ParseAsmDialectName(QStringLiteral("64tass"), &parsed));
    QCOMPARE(parsed, AsmDialect::k64tass);
    QVERIFY(ParseAsmDialectName(QStringLiteral("kickasm"), &parsed));
    QCOMPARE(parsed, AsmDialect::kKickAssembler);
    QVERIFY(ParseAsmDialectName(QStringLiteral("ca65"), &parsed));
    QCOMPARE(parsed, AsmDialect::kCa65);
    QVERIFY(ParseAsmDialectName(QStringLiteral("ACME"), &parsed));
    QCOMPARE(parsed, AsmDialect::kAcme);
    QVERIFY(ParseAsmDialectName(QStringLiteral("dasm"), &parsed));
    QCOMPARE(parsed, AsmDialect::kDasm);
    QVERIFY(!ParseAsmDialectName(QStringLiteral("unknown_asm"), &parsed));

    // Verify 64tass is the default ExportProperties dialect and formats cleanly.
    const State::ExportProperties default_export_properties;
    QCOMPARE(default_export_properties.asmDialect, AsmDialect::k64tass);
    QCOMPARE(FormatAsmHexConst(AsmDialect::k64tass, QStringLiteral("ENT_BAT"), 0x05U, 2),
        QStringLiteral("ENT_BAT = $05"));
    QCOMPARE(FormatAsmLabel(AsmDialect::k64tass, QStringLiteral("my_map")), QStringLiteral("my_map"));

    QCOMPARE(FormatAsmHexConst(AsmDialect::kKickAssembler, QStringLiteral("ENT_BAT"), 0x05U, 2),
        QStringLiteral(".const ENT_BAT = $05"));
    QCOMPARE(FormatAsmHexConst(AsmDialect::kAcme, QStringLiteral("ENT_BAT"), 0x05U, 2),
        QStringLiteral("ENT_BAT = $05"));
    QCOMPARE(FormatAsmLabel(AsmDialect::kAcme, QStringLiteral("my_map")), QStringLiteral("my_map"));
    QCOMPARE(FormatAsmLabel(AsmDialect::kCa65, QStringLiteral("my_map")), QStringLiteral("my_map:"));
    QCOMPARE(QString::fromLatin1(GetAsmDialectSpec(AsmDialect::kDasm).byteDirective), QStringLiteral("    dc.b "));

    // 4x3 row-major map:
    //  0  1  2  3
    //  4  5  6  7
    //  8  9 10 11
    const std::vector<uint8_t> row_major = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    const std::vector<uint8_t> column_major = ReorderMapCells(
        row_major, QSize(4, 3), MapExportOrder::kColumnMajor, QSize(2, 2));
    const std::vector<uint8_t> expected_column_major = { 0, 4, 8, 1, 5, 9, 2, 6, 10, 3, 7, 11 };
    QCOMPARE(column_major, expected_column_major);

    // 2x2 rooms with bottom edge rooms of height 1:
    // Room(0,0): 0,1,4,5 | Room(1,0): 2,3,6,7 | Room(0,1): 8,9 | Room(1,1): 10,11
    const std::vector<uint8_t> room_sliced = ReorderMapCells(
        row_major, QSize(4, 3), MapExportOrder::kRoomSliced, QSize(2, 2));
    const std::vector<uint8_t> expected_rooms = { 0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 10, 11 };
    QCOMPARE(room_sliced, expected_rooms);

    // Signed-header 6502 RLE round-trip across empty, long run (> 127), and mixed literals.
    std::vector<uint8_t> payload;
    payload.insert(payload.end(), 200U, 0xAAU);
    payload.push_back(0x01U);
    payload.push_back(0x02U);
    payload.push_back(0x03U);
    payload.insert(payload.end(), 5U, 0x55U);
    payload.push_back(0x7FU);

    const std::vector<uint8_t> encoded = EncodeRle(payload);
    QVERIFY(!encoded.empty());
    QCOMPARE(encoded.back(), uint8_t { 0x00U });
    QVERIFY(encoded.size() < payload.size());

    std::vector<uint8_t> decoded;
    QVERIFY(DecodeRle(encoded.data(), encoded.size(), &decoded));
    QCOMPARE(decoded, payload);

    // Empty input -> single 0x00 sentinel.
    const std::vector<uint8_t> empty_encoded = EncodeRle(std::vector<uint8_t> { });
    QCOMPARE(empty_encoded.size(), size_t { 1U });
    QCOMPARE(empty_encoded[0], uint8_t { 0x00U });
    QVERIFY(DecodeRle(empty_encoded.data(), empty_encoded.size(), &decoded));
    QVERIFY(decoded.empty());

    // Truncated stream must fail cleanly.
    static constexpr std::array<uint8_t, 2> kTruncatedRle = { 0x05U, 0x11U };
    QVERIFY(!DecodeRle(kTruncatedRle.data(), kTruncatedRle.size(), &decoded));
}

void TestEntitiesExportAndCli::testEntityLayerCommandsAndExports()
{
    using vchar64::AsmDialect;
    using vchar64::DeserializeEntityLayerChunk;
    using vchar64::EntitySortOrder;
    using vchar64::EntityType;
    using vchar64::MakeDefaultEntityTypes;
    using vchar64::MapEntity;
    using vchar64::MapEntityLayer;
    using vchar64::MapTriggerZone;
    using vchar64::Result;
    using vchar64::SerializeEntityLayerChunk;
    using vchar64::SortEntitiesForExport;

    State state;
    state.setMapSize(QSize(16, 12));

    std::vector<EntityType> types = MakeDefaultEntityTypes();
    QVERIFY(types.size() >= 4U);
    QCOMPARE(types[0].macroIdentifier(), QStringLiteral("ENT_PLAYER"));
    state.setEntityTypes(types);
    QCOMPARE(state.entityTypes().size(), types.size());

    // SetEntityTypesCommand::undo() and redo() restore exact entity types list.
    state.undo();
    QVERIFY(state.entityTypes().empty());
    state.redo();
    QCOMPARE(state.entityTypes(), types);

    MapEntityLayer layer;
    layer.entities.push_back(MapEntity { 10U, 2U, 1U, { 3U, 4U, 0U, 0U } });
    layer.entities.push_back(MapEntity { 2U, 8U, 0U, { 1U, 0U, 0U, 0U } });
    layer.entities.push_back(MapEntity { 9U, 1U, 2U, { 7U, 8U, 0U, 0U } });
    layer.zones.push_back(MapTriggerZone { 1U, 1U, 4U, 3U, 5U, QStringLiteral("BossGate") });

    state.setMapEntityLayer(0, layer);
    QCOMPARE(state.entityLayer(0).entities.size(), size_t { 3U });
    QCOMPARE(state.entityLayer(0).zones.size(), size_t { 1U });

    // Undo / Redo entity layer edits.
    state.undo();
    QVERIFY(state.entityLayer(0).isEmpty());
    state.redo();
    QCOMPARE(state.entityLayer(0).entities.size(), size_t { 3U });

    // Sort orders: kByX, kByY, kByRoom (8x6 rooms -> (2,8) is Room 2, (9,1)&(10,2) are Room 1).
    const std::vector<MapEntity> by_x = SortEntitiesForExport(
        layer.entities, EntitySortOrder::kByX, QSize(16, 12), QSize(8, 6));
    QCOMPARE(by_x[0].x, uint16_t { 2U });
    QCOMPARE(by_x[1].x, uint16_t { 9U });
    QCOMPARE(by_x[2].x, uint16_t { 10U });

    const std::vector<MapEntity> by_y = SortEntitiesForExport(
        layer.entities, EntitySortOrder::kByY, QSize(16, 12), QSize(8, 6));
    QCOMPARE(by_y[0].y, uint16_t { 1U });
    QCOMPARE(by_y[1].y, uint16_t { 2U });
    QCOMPARE(by_y[2].y, uint16_t { 8U });

    const std::vector<MapEntity> by_room = SortEntitiesForExport(
        layer.entities, EntitySortOrder::kByRoom, QSize(16, 12), QSize(8, 6));
    // Room (1,0) = index 1 precedes Room (0,1) = index 2.
    QCOMPARE(by_room[0].x, uint16_t { 9U });
    QCOMPARE(by_room[1].x, uint16_t { 10U });
    QCOMPARE(by_room[2].x, uint16_t { 2U });

    // Map flip mirrors entity X coordinates cleanly and is undoable.
    state.mapFlipHorizontally(QRect());
    QCOMPARE(state.entityLayer(0).entities[0].x, uint16_t { 5U }); // 15 - 10 = 5.
    QCOMPARE(state.entityLayer(0).entities[1].x, uint16_t { 13U }); // 15 - 2 = 13.
    state.undo();
    QCOMPARE(state.entityLayer(0).entities[0].x, uint16_t { 10U });

    // Binary ENTY chunk round-trip.
    const QByteArray chunk = SerializeEntityLayerChunk(state.entityTypes(), state.entityLayers());
    std::vector<EntityType> decoded_types;
    std::vector<MapEntityLayer> decoded_layers;
    QVERIFY(DeserializeEntityLayerChunk(chunk, 1U, &decoded_types, &decoded_layers));
    QCOMPARE(decoded_types, state.entityTypes());
    QCOMPARE(decoded_layers, state.entityLayers());

    // RAW, PRG, ASM (KickAssembler), and C entity exports.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString raw_path = temp_dir.filePath(QStringLiteral("ents.raw"));
    const QString prg_path = temp_dir.filePath(QStringLiteral("ents.prg"));
    const QString asm_path = temp_dir.filePath(QStringLiteral("ents.asm"));
    const QString c_path = temp_dir.filePath(QStringLiteral("ents.c"));

    const Result<qint64> raw_result = StateExport::saveEntitiesRaw(
        raw_path, layer, types, QSize(16, 12), QSize(8, 6), EntitySortOrder::kByX);
    QVERIFY(raw_result.isOk());
    const QByteArray raw_bytes = ReadWholeFile(raw_path);
    const QByteArray expected_raw = QByteArray::fromHex(
        "02080001" // (2, 8), Player (1 param: 1)
        "09010207" // (9, 1), Item (1 param: 7)
        "0a02010304" // (10, 2), Enemy (2 params: 3, 4)
        "ff" // Entity end sentinel
        "0101040305" // Trigger zone: (1, 1, 4x3, tag=5)
        "ff"); // Trigger zone end sentinel
    QCOMPARE(raw_bytes, expected_raw);

    const Result<qint64> prg_result = StateExport::saveEntitiesPRG(
        prg_path, layer, types, QSize(16, 12), QSize(8, 6), EntitySortOrder::kByX, 0x5C00U);
    QVERIFY(prg_result.isOk());
    const QByteArray prg_bytes = ReadWholeFile(prg_path);
    QCOMPARE(prg_bytes.size(), raw_bytes.size() + 2);
    QCOMPARE(static_cast<uint8_t>(prg_bytes[0]), uint8_t { 0x00U });
    QCOMPARE(static_cast<uint8_t>(prg_bytes[1]), uint8_t { 0x5CU });

    const Result<qint64> asm_result = StateExport::saveEntitiesAsm(
        asm_path,
        layer,
        types,
        QSize(16, 12),
        QSize(8, 6),
        EntitySortOrder::kByX,
        QStringLiteral("level1_entities"),
        AsmDialect::kKickAssembler);
    QVERIFY(asm_result.isOk());
    const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
    QVERIFY(asm_text.contains(QStringLiteral(".const ENT_PLAYER = $00")));
    QVERIFY(asm_text.contains(QStringLiteral("$ff")));
    QVERIFY(asm_text.contains(QStringLiteral("BossGate")));

    const Result<qint64> c_result = StateExport::saveEntitiesC(
        c_path,
        layer,
        types,
        QSize(16, 12),
        QSize(8, 6),
        EntitySortOrder::kByX,
        QStringLiteral("level1_entities"));
    QVERIFY(c_result.isOk());
    const QString c_text = QString::fromUtf8(ReadWholeFile(c_path));
    QVERIFY(c_text.contains(QStringLiteral("#define ENT_PLAYER 0U")));
    QVERIFY(c_text.contains(QStringLiteral("level1_entities_zones")));
}

void TestEntitiesExportAndCli::testVariableMapsColorOverridesRoomGridV6RoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Default uniform project writes v6 with zero v6_flags (no variable sizes or chunks).
    {
        State uniform_state;
        const QString uniform_path = temp_dir.filePath(QStringLiteral("uniform.vchar64proj"));
        QVERIFY(uniform_state.saveProject(uniform_path).isOk());
        const QByteArray raw = ReadWholeFile(uniform_path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader)));
        QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 6U });
        QCOMPARE(static_cast<uint8_t>(raw[45]), uint8_t { 0U });
    }

    // 2. Project with variable per-map sizes, per-map $D021-$D024 override, Room Grid,
    //    entities, and extended export options saves as v6 and round-trips completely.
    State source_state;
    source_state.setColorForPen(State::PEN_BACKGROUND, 0);
    source_state.setColorForPen(State::PEN_MULTICOLOR1, 11);
    source_state.setColorForPen(State::PEN_MULTICOLOR2, 12);
    source_state.setMapSize(QSize(20, 12));
    source_state.mapPaint(QPoint(3, 4), 7, false);

    source_state.mapAdd();
    QCOMPARE(source_state.getMapIndex(), 1);
    source_state.setActiveMapSize(QSize(40, 15));
    QVERIFY(!source_state.hasUniformMapSizes());
    QCOMPARE(source_state.getMapSize(0), QSize(20, 12));
    QCOMPARE(source_state.getMapSize(1), QSize(40, 15));
    source_state.mapPaint(QPoint(35, 14), 19, false);

    // Undo/Redo active map resize preserves map 0 and map 1 independently.
    source_state.undo(); // Undo paint.
    source_state.undo(); // Undo setActiveMapSize.
    QVERIFY(source_state.hasUniformMapSizes());
    source_state.redo(); // Redo setActiveMapSize.
    source_state.redo(); // Redo paint.
    QCOMPARE(source_state.getMapSize(1), QSize(40, 15));
    QCOMPARE(source_state.getTileIndexFromMap(1, QPoint(35, 14)), 19);

    // Per-map $D021-$D024 color override on map 1.
    State::MapColorOverride color_override;
    color_override.enabled = true;
    color_override.penColors = { 6U, 14U, 3U, 7U, 1U };
    source_state.setMapColorOverride(1, color_override);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
    source_state.setMapIndex(0);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
    source_state.setMapIndex(1);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    // SetMapColorOverrideCommand::undo() and redo().
    source_state.undo();
    QVERIFY(!source_state.mapColorOverride(1).enabled);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
    source_state.redo();
    QVERIFY(source_state.mapColorOverride(1).enabled);
    QCOMPARE(source_state.mapColorOverride(1).penColors, color_override.penColors);
    QCOMPARE(source_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    // Room Grid config + SetRoomGridCommand::undo() and redo().
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(10, 5);
    grid.showRoomIndices = true;
    source_state.setRoomGrid(grid);
    QCOMPARE(source_state.roomGrid(), grid);
    source_state.undo();
    QVERIFY(!source_state.hasCustomRoomGrid());
    source_state.redo();
    QCOMPARE(source_state.roomGrid(), grid);

    // Entities & trigger zones on map 1.
    source_state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer1;
    layer1.entities.push_back(vchar64::MapEntity { 12U, 7U, 1U, { 9U, 2U, 0U, 0U } });
    layer1.zones.push_back(vchar64::MapTriggerZone { 0U, 0U, 10U, 5U, 42U, QStringLiteral("RoomZero") });
    source_state.setMapEntityLayer(1, layer1);

    // Extended export properties.
    State::ExportProperties export_properties = source_state.getExportProperties();
    export_properties.asmDialect = vchar64::AsmDialect::kKickAssembler;
    export_properties.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    export_properties.rleCompressMap = true;
    export_properties.bundleSingleFile = true;
    export_properties.entitySortOrder = vchar64::EntitySortOrder::kByRoom;
    export_properties.entitiesAddress = 0x5E00U;
    source_state.setExportProperties(export_properties);

    const QString v6_path = temp_dir.filePath(QStringLiteral("tier2_v6.vchar64proj"));
    QVERIFY(source_state.saveProject(v6_path).isOk());

    const QByteArray v6_raw = ReadWholeFile(v6_path);
    QCOMPARE(static_cast<uint8_t>(v6_raw[5]), uint8_t { 6U });

    State loaded_state;
    const vchar64::Result<vchar64::ImportReport> load_result = loaded_state.openFile(v6_path);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));

    QCOMPARE(loaded_state.getMapCount(), 2);
    QCOMPARE(loaded_state.getMapSize(0), QSize(20, 12));
    QCOMPARE(loaded_state.getMapSize(1), QSize(40, 15));
    QCOMPARE(loaded_state.getTileIndexFromMap(0, QPoint(3, 4)), 7);
    QCOMPARE(loaded_state.getTileIndexFromMap(1, QPoint(35, 14)), 19);

    QVERIFY(!loaded_state.mapColorOverride(0).enabled);
    QVERIFY(loaded_state.mapColorOverride(1).enabled);
    QCOMPARE(loaded_state.mapColorOverride(1).penColors, color_override.penColors);
    loaded_state.setMapIndex(1);
    QCOMPARE(loaded_state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    QCOMPARE(loaded_state.roomGrid(), grid);
    QCOMPARE(loaded_state.entityTypes(), source_state.entityTypes());
    QCOMPARE(loaded_state.entityLayer(1), layer1);

    const State::ExportProperties loaded_export_properties = loaded_state.getExportProperties();
    QCOMPARE(loaded_export_properties.asmDialect, vchar64::AsmDialect::kKickAssembler);
    QCOMPARE(loaded_export_properties.mapExportOrder, vchar64::MapExportOrder::kRoomSliced);
    QCOMPARE(loaded_export_properties.rleCompressMap, true);
    QCOMPARE(loaded_export_properties.bundleSingleFile, true);
    QCOMPARE(loaded_export_properties.entitySortOrder, vchar64::EntitySortOrder::kByRoom);
    QCOMPARE(loaded_export_properties.entitiesAddress, uint16_t { 0x5E00U });
}

void TestEntitiesExportAndCli::testSingleFileBundleAndDialectsExport()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setMapSize(QSize(8, 4));
    state.mapPaint(QPoint(1, 2), 5, false);
    state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 2U, 1U, 0U, { 1U, 2U, 0U, 0U } });
    state.setMapEntityLayer(0, layer);

    State::ExportProperties export_properties = state.getExportProperties();
    export_properties.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_ENTITIES);
    export_properties.asmDialect = vchar64::AsmDialect::kKickAssembler;
    export_properties.mapExportOrder = vchar64::MapExportOrder::kColumnMajor;
    export_properties.rleCompressMap = true;
    export_properties.bundleSingleFile = true;
    export_properties.entitySortOrder = vchar64::EntitySortOrder::kByX;

    const QString bundle_asm = temp_dir.filePath(QStringLiteral("level_bundle.asm"));
    QVERIFY(state.exportAsm(bundle_asm, export_properties).isOk());
    const QString asm_output = QString::fromUtf8(ReadWholeFile(bundle_asm));
    QVERIFY(asm_output.contains(QStringLiteral("//")));
    QVERIFY(asm_output.contains(QStringLiteral(".const ENT_PLAYER = $00")));
    QVERIFY(asm_output.contains(QStringLiteral("charset:")));
    QVERIFY(asm_output.contains(QStringLiteral("map:")));
    QVERIFY(asm_output.contains(QStringLiteral("entities:")));

    // Verify ACME and DASM dialect syntax directives.
    export_properties.asmDialect = vchar64::AsmDialect::kAcme;
    const QString acme_asm = temp_dir.filePath(QStringLiteral("level_acme.asm"));
    QVERIFY(state.exportAsm(acme_asm, export_properties).isOk());
    QVERIFY(QString::fromUtf8(ReadWholeFile(acme_asm)).contains(QStringLiteral("!byte ")));

    export_properties.asmDialect = vchar64::AsmDialect::kDasm;
    const QString dasm_asm = temp_dir.filePath(QStringLiteral("level_dasm.asm"));
    QVERIFY(state.exportAsm(dasm_asm, export_properties).isOk());
    QVERIFY(QString::fromUtf8(ReadWholeFile(dasm_asm)).contains(QStringLiteral("    dc.b ")));

    // Single-file C17 bundle.
    const QString bundle_c = temp_dir.filePath(QStringLiteral("level_bundle.c"));
    QVERIFY(state.exportC(bundle_c, export_properties).isOk());
    const QString c_output = QString::fromUtf8(ReadWholeFile(bundle_c));
    QVERIFY(c_output.contains(QStringLiteral("#include <stdint.h>")));
    QVERIFY(c_output.contains(QStringLiteral("#define ENT_PLAYER 0U")));
    QVERIFY(c_output.contains(QStringLiteral("charset")));
    QVERIFY(c_output.contains(QStringLiteral("map")));
    QVERIFY(c_output.contains(QStringLiteral("entities")));
}

void TestEntitiesExportAndCli::testPetsciiImageConversion()
{
    Palette::setActivePalette(Palette::PEPTO);

    // Deterministic 2,048-byte fixed charset:
    // glyph 0: empty (0x00), glyph 1: solid (0xFF), glyph 2: horizontal stripes (0xFF/0x00),
    // glyph 3: vertical stripes (0xAA).
    std::vector<uint8_t> fixed_charset(2048U, 0x00U);
    for (size_t row = 0U; row < 8U; ++row) {
        fixed_charset[1U * 8U + row] = 0xFFU;
        fixed_charset[2U * 8U + row] = (row % 2U == 0U) ? 0xFFU : 0x00U;
        fixed_charset[3U * 8U + row] = 0xAAU;
    }

    QImage image(16, 8, QImage::Format_ARGB32);
    const QColor black_color = Palette::getColor(0);
    const QColor white_color = Palette::getColor(1);
    const QColor red_color = Palette::getColor(2);
    image.fill(black_color);

    // Cell (0,0): solid white -> matches glyph 1, fg 1.
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            image.setPixelColor(x, y, white_color);
        }
    }
    // Cell (1,0): vertical stripes (0xAA = bits 7,5,3,1) in red -> matches glyph 3, fg 2.
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            image.setPixelColor(8 + x, y, (x % 2 == 0) ? red_color : black_color);
        }
    }

    vchar64::ImageConversionOptions options;
    options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    options.petsciiMode = true;
    options.registerMode = vchar64::RegisterSelectionMode::kManual;
    options.manualBgColors[0] = 0U;
    options.customFixedCharset = fixed_charset;

    const vchar64::Result<vchar64::ImageConversionOutput> conversion_result = vchar64::convertImageToState(image, options);
    QVERIFY2(conversion_result.isOk(), qPrintable(conversion_result.errorMessage()));
    QVERIFY(conversion_result.value().state != nullptr);

    const State& converted_state = *conversion_result.value().state;
    QCOMPARE(converted_state.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(converted_state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(converted_state.getMapSize(), QSize(2, 1));
    QCOMPARE(converted_state.getTileIndexFromMap(QPoint(0, 0)), 1);
    QCOMPARE(converted_state.getColorFromMap(QPoint(0, 0)), 1);
    QCOMPARE(converted_state.getTileIndexFromMap(QPoint(1, 0)), 3);
    QCOMPARE(converted_state.getColorFromMap(QPoint(1, 0)), 2);
    QCOMPARE(converted_state.charset(), fixed_charset);
}

void TestEntitiesExportAndCli::testLuminanceVplAndCrtFilter()
{
    // 1. Luminance order is a valid bijection over 0..15 from Black (0) to White (1).
    std::array<bool, Palette::kColorCount> seen { };
    for (int color_index : Palette::kLuminanceOrder) {
        QVERIFY(color_index >= 0 && color_index < Palette::kColorCount);
        QVERIFY(!seen[static_cast<size_t>(color_index)]);
        seen[static_cast<size_t>(color_index)] = true;
    }
    QCOMPARE(Palette::kLuminanceOrder.front(), 0);
    QCOMPARE(Palette::kLuminanceOrder.back(), 1);

    // 2. VICE .vpl parsing + custom palette activation + preset clamp preservation.
    const QByteArray sample_vpl = "# VICE C64 sample palette\n"
                                  "00 00 00\n"
                                  "FF FF FF\n"
                                  "88 00 00\n"
                                  "AA FF EE\n"
                                  "CC 44 CC\n"
                                  "00 CC 55\n"
                                  "00 00 AA\n"
                                  "EE EE 77\n"
                                  "DD 88 55\n"
                                  "66 44 00\n"
                                  "FF 77 77\n"
                                  "33 33 33\n"
                                  "77 77 77\n"
                                  "AA FF 66\n"
                                  "00 88 FF\n"
                                  "BB BB BB\n";
    std::array<QColor, Palette::kColorCount> parsed_colors;
    QString error_message;
    QVERIFY2(Palette::parseVpl(sample_vpl, &parsed_colors, &error_message), qPrintable(error_message));
    QCOMPARE(parsed_colors[2], QColor(0x88, 0x00, 0x00));
    QCOMPARE(parsed_colors[14], QColor(0x00, 0x88, 0xFF));

    // Malformed VPL must fail.
    QVERIFY(!Palette::parseVpl(QByteArray("00 00 00\nGG 00 00\n"), &parsed_colors, &error_message));

    Palette::setCustomPalette(parsed_colors);
    QVERIFY(Palette::hasCustomPalette());
    QVERIFY(Palette::activePalette() >= Palette::kPaletteCount);
    QCOMPARE(Palette::getColor(2), QColor(0x88, 0x00, 0x00));

    // Preset selection clears custom palette and retains kPaletteCount clamp behavior.
    Palette::setActivePalette(99);
    QVERIFY(!Palette::hasCustomPalette());
    QCOMPARE(Palette::activePalette(), static_cast<int>(Palette::COLODORE));
    Palette::setActivePalette(Palette::PEPTO);

    // 3. CRT / PAL filter blends horizontal chroma across sharp edge in place.
    QImage sharp(16, 8, QImage::Format_ARGB32);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 16; ++x) {
            sharp.setPixelColor(x, y, (x < 8) ? QColor(200, 40, 40) : QColor(40, 200, 200));
        }
    }
    QImage filtered = sharp.copy();
    vchar64::ApplyCrtPalEffectInPlace(filtered);
    QCOMPARE(filtered.size(), sharp.size());
    // Boundary pixel x=7 should shift toward cyan compared to interior x=2.
    QVERIFY(filtered.pixelColor(7, 0).green() > filtered.pixelColor(2, 0).green());
}

void TestEntitiesExportAndCli::testHeadlessCliEndToEnd()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State project_state;
    project_state.setMapSize(QSize(16, 10));
    project_state.mapPaint(QPoint(2, 3), 9, false);
    project_state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 4U, 5U, 1U, { 2U, 3U, 0U, 0U } });
    project_state.setMapEntityLayer(0, layer);
    const QString project_path = temp_dir.filePath(QStringLiteral("sample.vchar64proj"));
    QVERIFY(project_state.saveProject(project_path).isOk());

    // 1. `vchar64-cli info --json`.
    {
        QProcess process;
        process.start(cli_path, { QStringLiteral("info"), project_path, QStringLiteral("--json") });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QJsonDocument info_document = QJsonDocument::fromJson(process.readAllStandardOutput());
        QVERIFY(info_document.isObject());
        QCOMPARE(info_document.object().value(QStringLiteral("mapCount")).toInt(), 1);
    }

    // 2. `vchar64-cli export --format asm --dialect kickasm --map-order column-major --rle --bundle`.
    const QString asm_output_path = temp_dir.filePath(QStringLiteral("cli_out.asm"));
    {
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                asm_output_path,
                QStringLiteral("--format"),
                QStringLiteral("asm"),
                QStringLiteral("--dialect"),
                QStringLiteral("kickasm"),
                QStringLiteral("--map-order"),
                QStringLiteral("column-major"),
                QStringLiteral("--rle"),
                QStringLiteral("--bundle"),
                QStringLiteral("--sections"),
                QStringLiteral("charset,map,entities"),
                QStringLiteral("--entity-sort"),
                QStringLiteral("x"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QString text = QString::fromUtf8(ReadWholeFile(asm_output_path));
        QVERIFY(text.contains(QStringLiteral(".const ENT_ENEMY = $01")));
        QVERIFY(text.contains(QStringLiteral("map:")));
    }

    // 3. `vchar64-cli export --format prg --addr 0x2000 --sections charset` emits 0x00, 0x20 header.
    {
        const QString prg_base = temp_dir.filePath(QStringLiteral("cli_addr_hex.prg"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                prg_base,
                QStringLiteral("--format"),
                QStringLiteral("prg"),
                QStringLiteral("--addr"),
                QStringLiteral("0x2000"),
                QStringLiteral("--sections"),
                QStringLiteral("charset"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QByteArray prg_bytes = ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_addr_hex-charset.prg")));
        QVERIFY(prg_bytes.size() >= 2);
        QCOMPARE(static_cast<uint8_t>(prg_bytes[0]), uint8_t { 0x00U });
        QCOMPARE(static_cast<uint8_t>(prg_bytes[1]), uint8_t { 0x20U });
    }

    // 4. `--addr $4000` emits 0x00, 0x40 header (and applies to entities PRG too).
    {
        const QString prg_base = temp_dir.filePath(QStringLiteral("cli_addr_dollar.prg"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                prg_base,
                QStringLiteral("--format"),
                QStringLiteral("prg"),
                QStringLiteral("--addr"),
                QStringLiteral("$4000"),
                QStringLiteral("--sections"),
                QStringLiteral("charset,entities"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QByteArray charset_prg = ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_addr_dollar-charset.prg")));
        QVERIFY(charset_prg.size() >= 2);
        QCOMPARE(static_cast<uint8_t>(charset_prg[0]), uint8_t { 0x00U });
        QCOMPARE(static_cast<uint8_t>(charset_prg[1]), uint8_t { 0x40U });
        const QByteArray entities_prg = ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_addr_dollar-entities.prg")));
        QVERIFY(entities_prg.size() >= 2);
        QCOMPARE(static_cast<uint8_t>(entities_prg[0]), uint8_t { 0x00U });
        QCOMPARE(static_cast<uint8_t>(entities_prg[1]), uint8_t { 0x40U });
    }

    // 5. Invalid `--addr bogus` exits with code 2.
    {
        const QString prg_base = temp_dir.filePath(QStringLiteral("cli_addr_bad.prg"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                prg_base,
                QStringLiteral("--format"),
                QStringLiteral("prg"),
                QStringLiteral("--addr"),
                QStringLiteral("bogus"),
                QStringLiteral("--sections"),
                QStringLiteral("charset"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 2);
    }

    // 6. Empty `--sections ","` exits with code 2.
    {
        const QString prg_base = temp_dir.filePath(QStringLiteral("cli_sections_empty.prg"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                prg_base,
                QStringLiteral("--format"),
                QStringLiteral("prg"),
                QStringLiteral("--sections"),
                QStringLiteral(","),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 2);
    }

    // 7. [092] Plain-text `info`, multi-bank JSON `info`, `--format c`, `--map-width 16`,
    //    `--current-map`, directory `--out`, non-`.vchar64proj` input, and invalid/missing exits.
    {
        State multi_state;
        multi_state.setMapSize(QSize(8, 4));
        multi_state.mapPaint(QPoint(0, 0), 3, false);
        multi_state.addImportedMap(
            QSize(6, 5),
            State::MapBuffer(30U, uint16_t { 7U }),
            { },
            { },
            QStringLiteral("Dungeon"));
        multi_state.addCharsetBank(QStringLiteral("DungeonBank"), -1, nullptr, 0, -1);
        multi_state.setMapBankIndex(1, 1);
        const QString multi_path = temp_dir.filePath(QStringLiteral("multibank.vchar64proj"));
        QVERIFY(multi_state.saveProject(multi_path).isOk());

        // Plain-text info.
        {
            QProcess process;
            process.start(cli_path, { QStringLiteral("info"), multi_path });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QString stdout_text = QString::fromUtf8(process.readAllStandardOutput());
            QVERIFY(stdout_text.contains(QStringLiteral("Project:")));
            QVERIFY(stdout_text.contains(QStringLiteral("Banks:   2")));
            QVERIFY(stdout_text.contains(QStringLiteral("DungeonBank")));
            QVERIFY(stdout_text.contains(QStringLiteral("Dungeon")));
        }

        // Multi-bank JSON info.
        {
            QProcess process;
            process.start(cli_path, { QStringLiteral("info"), multi_path, QStringLiteral("--json") });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QJsonObject root = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
            QCOMPARE(root.value(QStringLiteral("mapCount")).toInt(), 2);
            const QJsonArray banks = root.value(QStringLiteral("banks")).toArray();
            QCOMPARE(banks.size(), 2);
            QCOMPARE(banks[1].toObject().value(QStringLiteral("name")).toString(), QStringLiteral("DungeonBank"));
            const QJsonArray maps = root.value(QStringLiteral("maps")).toArray();
            QCOMPARE(maps.size(), 2);
            QCOMPARE(maps[1].toObject().value(QStringLiteral("bank")).toInt(), 1);
        }

        // `--format c --bundle --sections charset,map`.
        {
            const QString c_out = temp_dir.filePath(QStringLiteral("bundle_out.c"));
            QProcess process;
            process.start(
                cli_path,
                {
                    QStringLiteral("export"),
                    multi_path,
                    QStringLiteral("-o"),
                    c_out,
                    QStringLiteral("--format"),
                    QStringLiteral("c"),
                    QStringLiteral("--bundle"),
                    QStringLiteral("--sections"),
                    QStringLiteral("charset,map"),
                });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QString c_text = QString::fromUtf8(ReadWholeFile(c_out));
            QVERIFY(c_text.contains(QStringLiteral("uint8_t")));
            QVERIFY(c_text.contains(QStringLiteral("charset")));
        }

        // `--map-width 16 --current-map 1` exports only Map 1 (6x5 = 30 cells * 2 bytes = 60 bytes).
        {
            const QString w16_base = temp_dir.filePath(QStringLiteral("only_map1.bin"));
            QProcess process;
            process.start(
                cli_path,
                {
                    QStringLiteral("export"),
                    multi_path,
                    QStringLiteral("-o"),
                    w16_base,
                    QStringLiteral("--format"),
                    QStringLiteral("raw"),
                    QStringLiteral("--map-width"),
                    QStringLiteral("16"),
                    QStringLiteral("--current-map"),
                    QStringLiteral("1"),
                    QStringLiteral("--sections"),
                    QStringLiteral("map"),
                });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QByteArray map1_bytes = ReadWholeFile(temp_dir.filePath(QStringLiteral("only_map1-map.bin")));
            QCOMPARE(map1_bytes.size(), 60);
            QCOMPARE(static_cast<uint8_t>(map1_bytes[0]), uint8_t { 7U });
            QCOMPARE(static_cast<uint8_t>(map1_bytes[1]), uint8_t { 0U });
            QVERIFY(!QFile::exists(temp_dir.filePath(QStringLiteral("only_map1-map_0.bin"))));
        }

        // Directory `--out` path creates `<dir>/<project_basename>-charset_b{0,1}.bin` on multi-bank projects.
        {
            const QString dir_out = temp_dir.filePath(QStringLiteral("cli_out_dir/"));
            QProcess process;
            process.start(
                cli_path,
                {
                    QStringLiteral("export"),
                    multi_path,
                    QStringLiteral("-o"),
                    dir_out,
                    QStringLiteral("--format"),
                    QStringLiteral("raw"),
                    QStringLiteral("--sections"),
                    QStringLiteral("charset"),
                });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QByteArray b0_bytes = ReadWholeFile(dir_out + QStringLiteral("multibank-charset_b0.bin"));
            const QByteArray b1_bytes = ReadWholeFile(dir_out + QStringLiteral("multibank-charset_b1.bin"));
            QCOMPARE(b0_bytes.size(), State::CHAR_BUFFER_SIZE);
            QCOMPARE(b1_bytes.size(), State::CHAR_BUFFER_SIZE);
        }

        // Non-`.vchar64proj` raw `.prg` charset input loads via `vchar64-cli info --json`.
        {
            const QString raw_prg = temp_dir.filePath(QStringLiteral("font_dump.prg"));
            QFile prg_file(raw_prg);
            QVERIFY(prg_file.open(QIODevice::WriteOnly));
            QByteArray prg_payload(2 + State::CHAR_BUFFER_SIZE, '\x00');
            prg_payload[0] = '\x00';
            prg_payload[1] = '\x38';
            prg_payload[2] = '\xAA';
            QCOMPARE(prg_file.write(prg_payload), prg_payload.size());
            prg_file.close();

            QProcess process;
            process.start(cli_path, { QStringLiteral("info"), raw_prg, QStringLiteral("--json") });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            const QJsonObject root = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
            QCOMPARE(root.value(QStringLiteral("chars")).toInt(), 256);
        }

        // Missing file -> exit 1; invalid command/flags -> exit 2.
        {
            QProcess missing_proc;
            missing_proc.start(cli_path, { QStringLiteral("info"), temp_dir.filePath(QStringLiteral("missing.vchar64proj")) });
            QVERIFY(missing_proc.waitForFinished(10000));
            QCOMPARE(missing_proc.exitCode(), 1);

            const std::array<QStringList, 5> bad_invocations {
                QStringList { QStringLiteral("bogus"), multi_path },
                QStringList { QStringLiteral("export"), multi_path, QStringLiteral("-o"), temp_dir.filePath(QStringLiteral("x.bin")), QStringLiteral("--format"), QStringLiteral("bogus") },
                QStringList { QStringLiteral("export"), multi_path, QStringLiteral("-o"), temp_dir.filePath(QStringLiteral("x.bin")), QStringLiteral("--map-width"), QStringLiteral("32") },
                QStringList { QStringLiteral("export"), multi_path, QStringLiteral("-o"), temp_dir.filePath(QStringLiteral("x.bin")), QStringLiteral("--current-map"), QStringLiteral("99") },
                QStringList { QStringLiteral("export"), multi_path, QStringLiteral("-o"), temp_dir.filePath(QStringLiteral("x.bin")), QStringLiteral("--format"), QStringLiteral("raw"), QStringLiteral("--bundle") },
            };
            for (const QStringList& args : bad_invocations) {
                QProcess bad_proc;
                bad_proc.start(cli_path, args);
                QVERIFY(bad_proc.waitForFinished(10000));
                QCOMPARE(bad_proc.exitCode(), 2);
            }
        }
    }
}

void TestEntitiesExportAndCli::testHeadlessCliSectionsAllEcmFullAndBundleFailClosed()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. `--sections all` on a Bitmap Multicolor + Kerning project must emit char-colors,
    //    screen-colors, AND kerning alongside standard sections.
    {
        State bitmap_state;
        bitmap_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        bitmap_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        bitmap_state.setMapSize(QSize(4, 3));
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(static_cast<size_t>(bitmap_state.maxTiles()), vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        kerning.glyphs[0] = vchar64::GlyphSpacingMetric { 1, 6U, U'A' };
        kerning.normalize(bitmap_state.maxTiles(), 8);
        bitmap_state.setFontKerningDirect(kerning);

        const QString bitmap_proj = temp_dir.filePath(QStringLiteral("bitmap_kern.vchar64proj"));
        QVERIFY(bitmap_state.saveProject(bitmap_proj).isOk());

        const QString all_base = temp_dir.filePath(QStringLiteral("all_out.bin"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                bitmap_proj,
                QStringLiteral("-o"),
                all_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("all"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("all_out-charset.bin"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("all_out-map.bin"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("all_out-char-colors.bin"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("all_out-screen-colors.bin"))));
        QVERIFY(QFileInfo::exists(temp_dir.filePath(QStringLiteral("all_out-kerning.bin"))));
    }

    // 2. ECM project with saved EXPORT_FEATURE_ECM_FULL_CHARSET: `--sections charset` preserves it
    //    (2,048 bytes), `--no-ecm-full-charset` overrides to 512 bytes, and `--ecm-full-charset` forces 2,048.
    {
        State ecm_state;
        ecm_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        State::ExportProperties props = ecm_state.exportProperties();
        props.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_ECM_FULL_CHARSET);
        ecm_state.setExportPropertiesDirect(props);
        const QString ecm_proj = temp_dir.filePath(QStringLiteral("ecm_full.vchar64proj"));
        QVERIFY(ecm_state.saveProject(ecm_proj).isOk());

        const QString preserved_base = temp_dir.filePath(QStringLiteral("ecm_preserved.bin"));
        QProcess proc_preserved;
        proc_preserved.start(
            cli_path,
            {
                QStringLiteral("export"),
                ecm_proj,
                QStringLiteral("-o"),
                preserved_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("charset"),
            });
        QVERIFY(proc_preserved.waitForFinished(10000));
        QCOMPARE(proc_preserved.exitCode(), 0);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_preserved-charset.bin"))).size(), 2048);

        const QString trimmed_base = temp_dir.filePath(QStringLiteral("ecm_trimmed.bin"));
        QProcess proc_trimmed;
        proc_trimmed.start(
            cli_path,
            {
                QStringLiteral("export"),
                ecm_proj,
                QStringLiteral("-o"),
                trimmed_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("charset"),
                QStringLiteral("--no-ecm-full-charset"),
            });
        QVERIFY(proc_trimmed.waitForFinished(10000));
        QCOMPARE(proc_trimmed.exitCode(), 0);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_trimmed-charset.bin"))).size(), 512);

        // Save an ECM project without EXPORT_FEATURE_ECM_FULL_CHARSET and force it via --ecm-full-charset.
        props.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET);
        ecm_state.setExportPropertiesDirect(props);
        const QString ecm_short_proj = temp_dir.filePath(QStringLiteral("ecm_short.vchar64proj"));
        QVERIFY(ecm_state.saveProject(ecm_short_proj).isOk());

        const QString forced_base = temp_dir.filePath(QStringLiteral("ecm_forced.bin"));
        QProcess proc_forced;
        proc_forced.start(
            cli_path,
            {
                QStringLiteral("export"),
                ecm_short_proj,
                QStringLiteral("-o"),
                forced_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("charset"),
                QStringLiteral("--ecm-full-charset"),
            });
        QVERIFY(proc_forced.waitForFinished(10000));
        QCOMPARE(proc_forced.exitCode(), 0);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("ecm_forced-charset.bin"))).size(), 2048);
    }

    // 3. Empty/comma-only `--sections`, mutually exclusive `--ecm-full-charset` + `--no-ecm-full-charset`,
    //    and `--bundle` with `--format raw`/`prg` must fail closed with exit code 2.
    State plain_state;
    const QString plain_proj = temp_dir.filePath(QStringLiteral("plain.vchar64proj"));
    QVERIFY(plain_state.saveProject(plain_proj).isOk());

    for (const QString& bad_sections : { QString(), QStringLiteral(" , ") }) {
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                plain_proj,
                QStringLiteral("-o"),
                temp_dir.filePath(QStringLiteral("empty_sec.bin")),
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                bad_sections,
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 2);
    }
    {
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                plain_proj,
                QStringLiteral("-o"),
                temp_dir.filePath(QStringLiteral("conflict_ecm.bin")),
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--ecm-full-charset"),
                QStringLiteral("--no-ecm-full-charset"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 2);
    }
    for (const QString& bad_fmt : { QStringLiteral("raw"), QStringLiteral("prg") }) {
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                plain_proj,
                QStringLiteral("-o"),
                temp_dir.filePath(QStringLiteral("bad_bundle_") + bad_fmt),
                QStringLiteral("--format"),
                bad_fmt,
                QStringLiteral("--bundle"),
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 2);
    }
}

void TestEntitiesExportAndCli::testWave3EntityClampCrtNanVplWhitespaceAndCliOutputGuards()
{
    // 1. MapEntityLayer::clampToMapSize() erases OOB/zero-size zones and clamps edge zones without UB.
    {
        vchar64::MapEntityLayer layer;
        layer.entities.push_back(vchar64::MapEntity { 9U, 7U, 1U, { 0U, 0U, 0U, 0U } }); // In-bounds corner.
        layer.entities.push_back(vchar64::MapEntity { 10U, 0U, 2U, { 0U, 0U, 0U, 0U } }); // OOB X.
        layer.entities.push_back(vchar64::MapEntity { 0U, 8U, 3U, { 0U, 0U, 0U, 0U } }); // OOB Y.

        layer.zones.push_back(vchar64::MapTriggerZone { 1U, 1U, 3U, 2U, 1U, QStringLiteral("Inner") });
        layer.zones.push_back(vchar64::MapTriggerZone { 10U, 1U, 2U, 2U, 2U, QStringLiteral("OobX") });
        layer.zones.push_back(vchar64::MapTriggerZone { 8U, 6U, 5U, 4U, 3U, QStringLiteral("EdgeClamp") });
        layer.zones.push_back(vchar64::MapTriggerZone { 2U, 2U, 0U, 3U, 4U, QStringLiteral("ZeroWidth") });
        layer.zones.push_back(vchar64::MapTriggerZone { 2U, 8U, 3U, 2U, 5U, QStringLiteral("OobY") });

        layer.clampToMapSize(QSize(10, 8));
        QCOMPARE(layer.entities.size(), size_t { 1U });
        QCOMPARE(layer.entities[0].x, uint16_t { 9U });
        QCOMPARE(layer.entities[0].y, uint16_t { 7U });

        QCOMPARE(layer.zones.size(), size_t { 3U });
        QCOMPARE(layer.zones[0].name, QStringLiteral("Inner"));
        QCOMPARE(layer.zones[0].width, uint16_t { 3U });
        QCOMPARE(layer.zones[0].height, uint16_t { 2U });
        QCOMPARE(layer.zones[1].name, QStringLiteral("EdgeClamp"));
        QCOMPARE(layer.zones[1].x, uint16_t { 8U });
        QCOMPARE(layer.zones[1].y, uint16_t { 6U });
        QCOMPARE(layer.zones[1].width, uint16_t { 2U });
        QCOMPARE(layer.zones[1].height, uint16_t { 2U });
        QCOMPARE(layer.zones[2].name, QStringLiteral("ZeroWidth"));
        QCOMPARE(layer.zones[2].width, uint16_t { 1U });
        QCOMPARE(layer.zones[2].height, uint16_t { 3U });
    }

    // 2. CrtFilter guards NaN/+Inf/-Inf options and rounds safely with std::lround.
    {
        QImage base(8, 4, QImage::Format_ARGB32);
        base.fill(QColor(100, 150, 200));

        const float quiet_nan = std::numeric_limits<float>::quiet_NaN();
        const float pos_inf = std::numeric_limits<float>::infinity();
        const float neg_inf = -std::numeric_limits<float>::infinity();

        for (const float bad_value : { quiet_nan, pos_inf, neg_inf }) {
            QImage filtered = base.copy();
            vchar64::ApplyCrtPalEffectInPlace(filtered, bad_value);
            QCOMPARE(filtered.size(), base.size());
            // Non-finite weights sanitize to 0.0f so the original pixel colors remain intact and valid.
            QCOMPARE(filtered.pixelColor(3, 0), QColor(100, 150, 200));
            QCOMPARE(filtered.pixelColor(3, 1), QColor(100, 150, 200));
        }
    }

    // 3. Palette::parseVpl accepts tab-delimited & mixed-whitespace lines; loadVplFile rejects oversized/missing files.
    {
        QByteArray tab_vpl = "# Tab-delimited VICE palette\r\n";
        for (int i = 0; i < Palette::kColorCount; ++i) {
            const QString hex = QStringLiteral("%1").arg(i * 16, 2, 16, QLatin1Char('0')).toUpper();
            tab_vpl += QStringLiteral("\t%1\t  %1 \t %1\t1\n").arg(hex).toUtf8();
        }
        std::array<QColor, Palette::kColorCount> parsed;
        QString error_message;
        QVERIFY2(Palette::parseVpl(tab_vpl, &parsed, &error_message), qPrintable(error_message));
        QCOMPARE(parsed[2], QColor(0x20, 0x20, 0x20));
        QCOMPARE(parsed[15], QColor(0xF0, 0xF0, 0xF0));
        QVERIFY(!Palette::parseVpl(tab_vpl, nullptr, &error_message));

        const int saved_palette = Palette::activePalette();
        const bool saved_custom = Palette::hasCustomPalette();
        std::array<QColor, Palette::kColorCount> saved_colors { };
        for (int i = 0; i < Palette::kColorCount; ++i) {
            saved_colors[static_cast<size_t>(i)] = Palette::getColor(i);
        }
        const auto restore_palette = qScopeGuard([&]() {
            if (saved_custom) {
                Palette::setCustomPalette(saved_colors);
            } else {
                Palette::setActivePalette(saved_palette);
            }
        });

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString valid_vpl_path = temp_dir.filePath(QStringLiteral("tabs.vpl"));
        {
            QFile valid_file(valid_vpl_path);
            QVERIFY(valid_file.open(QIODevice::WriteOnly));
            QCOMPARE(valid_file.write(tab_vpl), tab_vpl.size());
        }
        QVERIFY2(Palette::loadVplFile(valid_vpl_path, &error_message), qPrintable(error_message));
        QVERIFY(Palette::hasCustomPalette());
        QCOMPARE(Palette::getColor(2), QColor(0x20, 0x20, 0x20));
        QVERIFY(!Palette::loadVplFile(temp_dir.filePath(QStringLiteral("missing.vpl")), &error_message));

        // Oversized (> 64 KiB) VPL file must be rejected explicitly rather than silently truncated.
        const QString huge_vpl_path = temp_dir.filePath(QStringLiteral("oversized.vpl"));
        {
            QFile huge_file(huge_vpl_path);
            QVERIFY(huge_file.open(QIODevice::WriteOnly));
            QByteArray huge_payload = tab_vpl;
            huge_payload.append(QByteArray(70000, '#'));
            QCOMPARE(huge_file.write(huge_payload), huge_payload.size());
        }
        QVERIFY(!Palette::loadVplFile(huge_vpl_path, &error_message));
        QVERIFY(!error_message.isEmpty());
    }

    // 4. vchar64-cli rejects empty/whitespace --out (exit 2) and failed parent mkpath (exit 1).
    {
        const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
        QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());

        State empty_features_state;
        State::ExportProperties props = empty_features_state.exportProperties();
        props.features = 0U;
        empty_features_state.setExportPropertiesDirect(props);
        const QString project_path = temp_dir.filePath(QStringLiteral("cli_guard.vchar64proj"));
        QVERIFY(empty_features_state.saveProject(project_path).isOk());

        for (const QString& empty_out : { QString(), QStringLiteral("   ") }) {
            QProcess process;
            process.start(
                cli_path,
                {
                    QStringLiteral("export"),
                    project_path,
                    QStringLiteral("--out"),
                    empty_out,
                    QStringLiteral("--format"),
                    QStringLiteral("raw"),
                });
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 2);
        }

        // Create a regular file as the parent path component so QDir::mkpath() MUST fail.
        const QString blocking_file_path = temp_dir.filePath(QStringLiteral("not_a_dir"));
        {
            QFile blocker(blocking_file_path);
            QVERIFY(blocker.open(QIODevice::WriteOnly));
            blocker.write("block");
        }
        const QString unreachable_out = blocking_file_path + QStringLiteral("/nested/out.bin");
        QProcess mkpath_fail_process;
        mkpath_fail_process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("--out"),
                unreachable_out,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
            });
        QVERIFY(mkpath_fail_process.waitForFinished(10000));
        QCOMPARE(mkpath_fail_process.exitCode(), 1);
    }
}

void TestEntitiesExportAndCli::testCliPerBankInfoJsonAndExportAllSections()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Build the 3-bank heterogeneous fixture with Bank 0 = Text MC (so loaded
    // default Bank 0 is Text!), Bank 1 = Bitmap MC (600 chars, PER_CHAR),
    // Bank 2 = Text Hi-Res (1x1, GLOBAL), and Map 1 referencing Bank 1.
    State state;
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    state.setMapSize(QSize(16, 10));
    state.renameCharsetBank(0, QStringLiteral("Gameplay"));

    State::CharsetBuffer bitmap_chars = State::makeDefaultCharsetBuffer(600);
    bitmap_chars[599U * 8U] = 0xAAU;
    const int bank1 = state.addCharsetBank(
        QStringLiteral("Title Screen"),
        -1,
        &bitmap_chars,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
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

    state.mapAdd();
    state.setMapIndex(1);
    state.setActiveMapSize(QSize(40, 25));
    state.setMapBankIndex(1, 1);
    state.screenColorMapPaint(QPoint(0, 0), 0xB4U);

    state.mapAdd();
    state.setMapIndex(2);
    state.setActiveMapSize(QSize(40, 25));
    state.setMapBankIndex(2, 2);

    // Keep Bank 0 (Text) active when saving.
    state.setMapIndex(0);
    state.setActiveBankIndex(0);
    const QString project_path = temp_dir.filePath(QStringLiteral("heterogeneous_cli.vchar64proj"));
    QVERIFY(state.saveProject(project_path).isOk());

    // 1. Plain-text `vchar64-cli info` prints per-bank mode, color mode, chars, tile size & layout.
    {
        QProcess process;
        process.start(cli_path, { QStringLiteral("info"), project_path });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QString stdout_text = QString::fromUtf8(process.readAllStandardOutput());
        QVERIFY(stdout_text.contains(
            QStringLiteral("[0] Gameplay (text_multicolor, per_char_def, 256 chars, 2x2 arbitrary, tiles: 120)")));
        QVERIFY(stdout_text.contains(
            QStringLiteral("[1] Title Screen (bitmap_multicolor, per_char, 600 chars, 1x1 formulaic, tiles: 600)")));
        QVERIFY(stdout_text.contains(
            QStringLiteral("[2] HUD (text_hires, global, 256 chars, 1x1 formulaic, tiles: 256)")));
    }

    // 2. JSON `vchar64-cli info --json` reports per-bank and resolved per-map metadata.
    {
        QProcess process;
        process.start(cli_path, { QStringLiteral("info"), project_path, QStringLiteral("--json") });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
        const QJsonDocument doc = QJsonDocument::fromJson(process.readAllStandardOutput());
        QVERIFY(doc.isObject());
        const QJsonObject root = doc.object();
        const QJsonArray banks = root.value(QStringLiteral("banks")).toArray();
        QCOMPARE(banks.size(), 3);

        const QJsonObject b0 = banks[0].toObject();
        QCOMPARE(b0.value(QStringLiteral("mode")).toString(), QStringLiteral("text_multicolor"));
        QCOMPARE(b0.value(QStringLiteral("colorMode")).toString(), QStringLiteral("per_char_def"));
        QCOMPARE(b0.value(QStringLiteral("chars")).toInt(), 256);
        QCOMPARE(b0.value(QStringLiteral("tiles")).toInt(), 120);
        QCOMPARE(b0.value(QStringLiteral("tileWidth")).toInt(), 2);
        QCOMPARE(b0.value(QStringLiteral("tileHeight")).toInt(), 2);
        QCOMPARE(b0.value(QStringLiteral("tileLayoutMode")).toString(), QStringLiteral("arbitrary"));

        const QJsonObject b1 = banks[1].toObject();
        QCOMPARE(b1.value(QStringLiteral("mode")).toString(), QStringLiteral("bitmap_multicolor"));
        QCOMPARE(b1.value(QStringLiteral("colorMode")).toString(), QStringLiteral("per_char"));
        QCOMPARE(b1.value(QStringLiteral("chars")).toInt(), 600);
        QCOMPARE(b1.value(QStringLiteral("tiles")).toInt(), 600);
        QCOMPARE(b1.value(QStringLiteral("tileWidth")).toInt(), 1);
        QCOMPARE(b1.value(QStringLiteral("tileHeight")).toInt(), 1);
        QCOMPARE(b1.value(QStringLiteral("tileLayoutMode")).toString(), QStringLiteral("formulaic"));

        const QJsonArray maps = root.value(QStringLiteral("maps")).toArray();
        QCOMPARE(maps.size(), 3);
        QCOMPARE(maps[0].toObject().value(QStringLiteral("bank")).toInt(), 0);
        QCOMPARE(maps[0].toObject().value(QStringLiteral("mode")).toString(), QStringLiteral("text_multicolor"));
        QCOMPARE(maps[1].toObject().value(QStringLiteral("bank")).toInt(), 1);
        QCOMPARE(maps[1].toObject().value(QStringLiteral("mode")).toString(), QStringLiteral("bitmap_multicolor"));
        QCOMPARE(maps[2].toObject().value(QStringLiteral("bank")).toInt(), 2);
        QCOMPARE(maps[2].toObject().value(QStringLiteral("mode")).toString(), QStringLiteral("text_hires"));
    }

    // 3. `vchar64-cli export --format raw --sections all` exports Map 1's Bitmap screen colors
    //    even though Bank 0 (loaded active bank) is Text Multicolor.
    {
        const QString out_base = temp_dir.filePath(QStringLiteral("cli_mixed.bin"));
        QProcess process;
        process.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("all"),
                QStringLiteral("-o"),
                out_base,
            });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);

        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_mixed-charset_b0.bin"))).size(), 256 * 8);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_mixed-charset_b1.bin"))).size(), 600 * 8);
        QCOMPARE(ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_mixed-charset_b2.bin"))).size(), 256 * 8);
        const QByteArray map1_screen = ReadWholeFile(temp_dir.filePath(QStringLiteral("cli_mixed-screen-colors02.bin")));
        QCOMPARE(map1_screen.size(), 40 * 25);
        QCOMPARE(static_cast<uint8_t>(map1_screen[0]), uint8_t { 0xB4U });
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cli_mixed-screen-colors01.bin"))));
        QVERIFY(!QFileInfo::exists(temp_dir.filePath(QStringLiteral("cli_mixed-screen-colors03.bin"))));
    }
}

void TestEntitiesExportAndCli::testCliInfoReportsAllV6Metadata()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setHardwarePlatform(vchar64::HardwarePlatform::kC16Plus4Ted);

    vchar64::KeyMapConfig custom_keymap;
    custom_keymap.preset = vchar64::KeyMapPreset::kUserCustom;
    custom_keymap.customName = QStringLiteral("CustomKeys");
    custom_keymap.customTable = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kAsciiIdentity);
    state.setKeyMapConfig(custom_keymap);

    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 14U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 6U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 15U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 3U);

    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
    state.setMapSize(QSize(20, 12));
    state.mapRename(0, QStringLiteral("Overworld"));
    state.renameCharsetBank(0, QStringLiteral("Gameplay"));

    // Bank 0 metadata: CHCL, CHMT, TLTG, TLNM.
    state.setCharColorDirect(5, 9U);
    state.setCharMaterial(5, 1U);
    state.setCharMaterial(6, 2U);
    state.setTileTag(1, 42U);
    state.setTileName(0, QStringLiteral("Empty"));
    state.setTileName(1, QStringLiteral("Brick"));

    // Custom material palette (MTNM).
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    palette.entries[6].name = QStringLiteral("Spikes");
    palette.entries[6].color = QColor(0xAA, 0x22, 0x33, 0xFF);
    state.setMaterialPalette(palette);

    // Bank 1 (Bitmap Multicolor, 300 chars -> BNKS + MSCR) and Bank 2 (room-bank-compatible -> RBNK).
    State::CharsetBuffer bitmap_chars = State::makeDefaultCharsetBuffer(300);
    bitmap_chars[299U * 8U] = 0x55U;
    const int bank1 = state.addCharsetBank(
        QStringLiteral("Title"),
        -1,
        &bitmap_chars,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank1, 1);

    const int bank2 = state.addCharsetBank(
        QStringLiteral("Cave"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
    QCOMPARE(bank2, 2);

    // Map 1 with variable map size bound to Bitmap Bank 1 (MBNK + variableMapSizes + MSCR).
    state.mapAdd();
    state.setMapIndex(1);
    state.mapRename(1, QStringLiteral("TitleScreen"));
    state.setActiveMapSize(QSize(40, 25));
    state.setMapBankIndex(1, 1);
    state.screenColorMapPaint(QPoint(0, 0), 0xE2U);

    // Room Grid (ROOM), map color override (MCOL), room color override (RCOL), room bank override (RBNK).
    state.setMapIndex(0);
    state.setActiveBankIndex(0);
    state.setRoomGrid(State::RoomGridConfig { true, QSize(10, 6), false });
    state.setMapColorOverride(0, State::MapColorOverride { true, { 2U, 4U, 8U, 10U, 12U } });
    state.setRoomColorOverride(0, 1, State::RoomColorOverride { true, { 6U, 14U, 3U, 1U, 0U } });
    state.setRoomBankOverride(0, 1, 2);

    // Terrain set (TRRN).
    vchar64::TerrainSet terrain_set;
    terrain_set.name = QStringLiteral("Coastal");
    terrain_set.bankIndex = 0;
    terrain_set.matchType = vchar64::TerrainMatchType::kCorner4;
    terrain_set.emptyTile = 0U;
    terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Sand"), QColor(0xEE, 0xDD, 0x77) });
    terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Water"), QColor(0x22, 0x66, 0xCC) });
    terrain_set.tileMasks[1U] = vchar64::TerrainTileMask { 0U, { 1U, 1U, 2U, 2U } };
    state.setTerrainSets({ terrain_set });

    // Entities & Trigger Zones (ENTY).
    state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer0;
    layer0.entities.push_back(vchar64::MapEntity { 3U, 4U, 0U, { 1U, 2U, 3U, 4U } });
    layer0.zones.push_back(vchar64::MapTriggerZone { 1U, 2U, 5U, 3U, 7U, QStringLiteral("Portal") });
    state.setMapEntityLayer(0, layer0);

    // Font kerning (KERN).
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.defaultTrackingPx = 2U;
    kerning.glyphs.assign(16U, vchar64::GlyphSpacingMetric { 0, 12U, 0U });
    kerning.glyphs[0] = vchar64::GlyphSpacingMetric { 1, 10U, U'A' };
    kerning.glyphs[1] = vchar64::GlyphSpacingMetric { 0, 11U, U'V' };
    kerning.setPairDelta(0U, 1U, -2);
    kerning.normalize(16, 16);
    state.setFontKerning(kerning);

    // Animations (ANIM).
    vchar64::AnimationSet anims;
    anims.videoStandard = vchar64::VideoStandard::kNtsc60Hz;
    vchar64::TileAnimation torch_anim;
    torch_anim.name = QStringLiteral("Torch");
    torch_anim.bankIndex = 0;
    torch_anim.sourceTile = 1U;
    torch_anim.pingPong = true;
    torch_anim.frames = {
        vchar64::TileAnimationFrame { 1U, 6U },
        vchar64::TileAnimationFrame { 2U, 6U },
        vchar64::TileAnimationFrame { 3U, 6U },
    };
    anims.tileAnimations.push_back(torch_anim);
    vchar64::CharCycleAnimation water_cycle;
    water_cycle.name = QStringLiteral("Stream");
    water_cycle.bankIndex = 0;
    water_cycle.charIndex = 5U;
    water_cycle.direction = vchar64::CycleDirection::kRight;
    water_cycle.intervalFrames = 3U;
    water_cycle.multicolor = true;
    anims.charCycles.push_back(water_cycle);
    state.setAnimationSet(anims);

    // Export configuration (XOPT + custom PRG addresses).
    State::ExportProperties export_props = state.exportProperties();
    export_props.format = State::EXPORT_FORMAT_ASM;
    export_props.asmDialect = vchar64::AsmDialect::kCa65;
    export_props.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    export_props.mapWidth = State::MapExportWidth::k16Bit;
    export_props.rleCompressMap = true;
    export_props.bundleSingleFile = true;
    export_props.entitySortOrder = vchar64::EntitySortOrder::kByRoom;
    export_props.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET
        | State::EXPORT_FEATURE_MAP
        | State::EXPORT_FEATURE_TILES
        | State::EXPORT_FEATURE_KERNING
        | State::EXPORT_FEATURE_CHAR_MATERIALS
        | State::EXPORT_FEATURE_TILE_TAGS
        | State::EXPORT_FEATURE_ENTITIES);
    export_props.addresses[0] = 0x2000U;
    export_props.addresses[6] = 0x5420U;
    export_props.addresses[7] = 0x5820U;
    export_props.entitiesAddress = 0x6000U;
    state.setExportProperties(export_props);

    const QString project_path = temp_dir.filePath(QStringLiteral("full_v6_kitchen_sink.vchar64proj"));
    QVERIFY(state.saveProject(project_path).isOk());

    // 1. Verify `--json` surfaces EVERY v6 container field, chunk, and metadata structure.
    {
        QProcess process;
        process.start(cli_path, { QStringLiteral("info"), project_path, QStringLiteral("--json") });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);

        const QJsonDocument doc = QJsonDocument::fromJson(process.readAllStandardOutput());
        QVERIFY(doc.isObject());
        const QJsonObject root = doc.object();

        QCOMPARE(root.value(QStringLiteral("fileSize")).toInteger(), QFileInfo(project_path).size());
        QCOMPARE(root.value(QStringLiteral("bytesRead")).toInteger(), QFileInfo(project_path).size());
        QCOMPARE(root.value(QStringLiteral("bankCount")).toInt(), 3);
        QCOMPARE(root.value(QStringLiteral("mapCount")).toInt(), 2);

        const QJsonObject container = root.value(QStringLiteral("container")).toObject();
        QCOMPARE(container.value(QStringLiteral("format")).toString(), QStringLiteral("vchar64proj"));
        QCOMPARE(container.value(QStringLiteral("formatVersion")).toInt(), 6);
        QCOMPARE(container.value(QStringLiteral("hasVChar64Header")).toBool(), true);
        QCOMPARE(container.value(QStringLiteral("mapCellWidth")).toInt(), 2);
        QCOMPARE(container.value(QStringLiteral("variableMapSizes")).toBool(), true);
        QCOMPARE(container.value(QStringLiteral("perMapScreenColors")).toBool(), true);
        QCOMPARE(container.value(QStringLiteral("v6Flags")).toInt(), 7);
        QCOMPARE(container.value(QStringLiteral("v6FlagsHex")).toString(), QStringLiteral("0x07"));

        const QJsonArray chunks = container.value(QStringLiteral("chunks")).toArray();
        QCOMPARE(chunks.size(), 20);
        QStringList chunk_ids;
        for (const QJsonValue& value : chunks) {
            const QJsonObject chunk_obj = value.toObject();
            QCOMPARE(chunk_obj.value(QStringLiteral("recognized")).toBool(), true);
            chunk_ids.append(chunk_obj.value(QStringLiteral("id")).toString());
        }
        const QStringList expected_chunks {
            QStringLiteral("MNAM"),
            QStringLiteral("KERN"),
            QStringLiteral("CHCL"),
            QStringLiteral("CHMT"),
            QStringLiteral("TLTG"),
            QStringLiteral("TLNM"),
            QStringLiteral("MTNM"),
            QStringLiteral("TRRN"),
            QStringLiteral("ENTY"),
            QStringLiteral("MCOL"),
            QStringLiteral("RCOL"),
            QStringLiteral("ROOM"),
            QStringLiteral("XOPT"),
            QStringLiteral("ANIM"),
            QStringLiteral("HWP0"),
            QStringLiteral("KMAP"),
            QStringLiteral("BNKS"),
            QStringLiteral("MBNK"),
            QStringLiteral("RBNK"),
            QStringLiteral("MSCR"),
        };
        QCOMPARE(chunk_ids, expected_chunks);

        const QJsonObject hardware = root.value(QStringLiteral("hardware")).toObject();
        QCOMPARE(hardware.value(QStringLiteral("cliName")).toString(), QStringLiteral("ted"));
        QCOMPARE(hardware.value(QStringLiteral("isCustom")).toBool(), true);

        const QJsonObject keymap_obj = root.value(QStringLiteral("keyMapConfig")).toObject();
        QCOMPARE(keymap_obj.value(QStringLiteral("presetName")).toString(), QStringLiteral("custom"));
        QCOMPARE(keymap_obj.value(QStringLiteral("customName")).toString(), QStringLiteral("CustomKeys"));

        const QJsonObject colors = root.value(QStringLiteral("baseColors")).toObject();
        QCOMPARE(colors.value(QStringLiteral("bg0")).toInt(), 0);
        QCOMPARE(colors.value(QStringLiteral("mc1")).toInt(), 14);
        QCOMPARE(colors.value(QStringLiteral("mc2")).toInt(), 6);
        QCOMPARE(colors.value(QStringLiteral("fg")).toInt(), 15);
        QCOMPARE(colors.value(QStringLiteral("bg3")).toInt(), 3);

        const QJsonObject room_grid = root.value(QStringLiteral("roomGrid")).toObject();
        QCOMPARE(room_grid.value(QStringLiteral("enabled")).toBool(), true);
        QCOMPARE(room_grid.value(QStringLiteral("roomWidth")).toInt(), 10);
        QCOMPARE(room_grid.value(QStringLiteral("roomHeight")).toInt(), 6);
        QCOMPARE(room_grid.value(QStringLiteral("showRoomIndices")).toBool(), false);

        const QJsonObject export_obj = root.value(QStringLiteral("export")).toObject();
        QCOMPARE(export_obj.value(QStringLiteral("format")).toString(), QStringLiteral("asm"));
        QCOMPARE(export_obj.value(QStringLiteral("asmDialect")).toString(), QStringLiteral("ca65"));
        QCOMPARE(export_obj.value(QStringLiteral("mapExportOrder")).toString(), QStringLiteral("room-sliced"));
        QCOMPARE(export_obj.value(QStringLiteral("mapWidth")).toString(), QStringLiteral("16"));
        QCOMPARE(export_obj.value(QStringLiteral("rleCompressMap")).toBool(), true);
        QCOMPARE(export_obj.value(QStringLiteral("bundleSingleFile")).toBool(), true);
        QCOMPARE(export_obj.value(QStringLiteral("entitySortOrder")).toString(), QStringLiteral("room"));
        QCOMPARE(
            export_obj.value(QStringLiteral("addressesHex")).toObject().value(QStringLiteral("charset")).toString(),
            QStringLiteral("$2000"));
        QCOMPARE(
            export_obj.value(QStringLiteral("addressesHex")).toObject().value(QStringLiteral("entities")).toString(),
            QStringLiteral("$6000"));

        const QJsonObject kerning_obj = root.value(QStringLiteral("kerning")).toObject();
        QCOMPARE(kerning_obj.value(QStringLiteral("enabled")).toBool(), true);
        QCOMPARE(kerning_obj.value(QStringLiteral("defaultTrackingPx")).toInt(), 2);
        QCOMPARE(kerning_obj.value(QStringLiteral("glyphCount")).toInt(), 300);
        QCOMPARE(kerning_obj.value(QStringLiteral("labeledGlyphCount")).toInt(), 2);
        QCOMPARE(kerning_obj.value(QStringLiteral("pairCount")).toInt(), 1);
        QVERIFY(kerning_obj.value(QStringLiteral("binaryBytes")).toInteger() > 0);

        const QJsonObject mat_obj = root.value(QStringLiteral("materialPalette")).toObject();
        QCOMPARE(mat_obj.value(QStringLiteral("isCustom")).toBool(), true);
        QCOMPARE(mat_obj.value(QStringLiteral("assignedChars")).toInt(), 2);
        const QJsonArray mat_entries = mat_obj.value(QStringLiteral("entries")).toArray();
        QCOMPARE(mat_entries.size(), 16);
        QCOMPARE(mat_entries[6].toObject().value(QStringLiteral("name")).toString(), QStringLiteral("Spikes"));
        QCOMPARE(mat_entries[1].toObject().value(QStringLiteral("assignedChars")).toInt(), 1);

        const QJsonArray terrains = root.value(QStringLiteral("terrainSets")).toArray();
        QCOMPARE(terrains.size(), 1);
        QCOMPARE(terrains[0].toObject().value(QStringLiteral("name")).toString(), QStringLiteral("Coastal"));
        QCOMPARE(terrains[0].toObject().value(QStringLiteral("matchType")).toString(), QStringLiteral("corner4"));
        QCOMPARE(terrains[0].toObject().value(QStringLiteral("taggedTileCount")).toInt(), 1);

        const QJsonArray ent_types = root.value(QStringLiteral("entityTypes")).toArray();
        QCOMPARE(ent_types.size(), 4);

        const QJsonObject anims_obj = root.value(QStringLiteral("animations")).toObject();
        QCOMPARE(anims_obj.value(QStringLiteral("videoStandard")).toString(), QStringLiteral("ntsc"));
        QCOMPARE(anims_obj.value(QStringLiteral("tileAnimations")).toArray().size(), 1);
        QCOMPARE(anims_obj.value(QStringLiteral("charCycles")).toArray().size(), 1);

        const QJsonArray banks = root.value(QStringLiteral("banks")).toArray();
        QCOMPARE(banks.size(), 3);
        const QJsonObject bank0 = banks[0].toObject();
        QCOMPARE(bank0.value(QStringLiteral("assignedMaterials")).toInt(), 2);
        QCOMPARE(bank0.value(QStringLiteral("assignedTileTags")).toInt(), 1);
        QCOMPARE(bank0.value(QStringLiteral("namedTileCount")).toInt(), 2);
        QCOMPARE(bank0.value(QStringLiteral("nonDefaultCharColors")).toInt(), 1);

        const QJsonArray maps = root.value(QStringLiteral("maps")).toArray();
        QCOMPARE(maps.size(), 2);
        const QJsonObject map0 = maps[0].toObject();
        QCOMPARE(map0.value(QStringLiteral("colorOverride")).toBool(), true);
        QCOMPARE(map0.value(QStringLiteral("roomColorOverrides")).toInt(), 1);
        QCOMPARE(map0.value(QStringLiteral("roomBankOverrides")).toInt(), 1);
        QCOMPARE(map0.value(QStringLiteral("entities")).toInt(), 1);
        QCOMPARE(map0.value(QStringLiteral("zones")).toInt(), 1);
        QCOMPARE(map0.value(QStringLiteral("roomCount")).toInt(), 4);
        QCOMPARE(maps[1].toObject().value(QStringLiteral("hasScreenColorMap")).toBool(), true);
    }

    // 2. Verify plain-text `vchar64-cli info` prints all sections cleanly.
    {
        QProcess process;
        process.start(cli_path, { QStringLiteral("info"), project_path });
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);

        const QString out = QString::fromUtf8(process.readAllStandardOutput());
        QVERIFY(out.contains(QStringLiteral("Format:  vchar64proj v6")));
        QVERIFY(out.contains(QStringLiteral("v6-flags: 0x07")));
        QVERIFY(out.contains(QStringLiteral("Chunks:  20")));
        QVERIFY(out.contains(QStringLiteral("MSCR")));
        QVERIFY(out.contains(QStringLiteral("CustomKeys")));
        QVERIFY(out.contains(QStringLiteral("BG0($D021)=0, MC1/BG1($D022)=14, MC2/BG2($D023)=6, FG($D800)=15, BG3($D024)=3")));
        QVERIFY(out.contains(QStringLiteral("Rooms:   enabled (10x6 tiles, show-indices: no)")));
        QVERIFY(out.contains(QStringLiteral("Export:  format=asm, dialect=ca65, map-order=room-sliced, map-width=16, rle=yes, bundle=yes, entity-sort=room")));
        QVERIFY(out.contains(QStringLiteral("charset=$2000")));
        QVERIFY(out.contains(QStringLiteral("entities=$6000")));
        QVERIFY(out.contains(QStringLiteral("Kerning: enabled (tracking: 2 px, glyphs: 300, labeled: 2, pairs: 1")));
        QVERIFY(out.contains(QStringLiteral("[6] Spikes (MAT_SPIKES)")));
        QVERIFY(out.contains(QStringLiteral("[0] Coastal (bank: 0, corner4")));
        QVERIFY(out.contains(QStringLiteral("Anims:   1 tile, 1 char-cycles (NTSC 60 Hz)")));
        QVERIFY(out.contains(QStringLiteral("Tile [0] Torch")));
        QVERIFY(out.contains(QStringLiteral("CharCycle [0] Stream")));
        QVERIFY(out.contains(QStringLiteral("Banks:   3")));
        QVERIFY(out.contains(QStringLiteral("[1]=\"Brick\"")));
        QVERIFY(out.contains(QStringLiteral("Maps:    2 (sizes: variable, total cells: 1240)")));
        QVERIFY(out.contains(QStringLiteral("room 1->bank 2")));
        QVERIFY(out.contains(QStringLiteral("zone: \"Portal\" (tag: 7) at (1,2) 5x3")));
    }

    // 3. Verify single-bank default projects still show `Banks:   1` and JSON `banks` array.
    {
        State single_state;
        const QString single_path = temp_dir.filePath(QStringLiteral("single_bank.vchar64proj"));
        QVERIFY(single_state.saveProject(single_path).isOk());

        QProcess text_proc;
        text_proc.start(cli_path, { QStringLiteral("info"), single_path });
        QVERIFY(text_proc.waitForFinished(10000));
        QCOMPARE(text_proc.exitCode(), 0);
        const QString text_out = QString::fromUtf8(text_proc.readAllStandardOutput());
        QVERIFY(text_out.contains(QStringLiteral("Banks:   1")));
        QVERIFY(text_out.contains(QStringLiteral("Format:  vchar64proj v6")));

        QProcess json_proc;
        json_proc.start(cli_path, { QStringLiteral("info"), single_path, QStringLiteral("--json") });
        QVERIFY(json_proc.waitForFinished(10000));
        QCOMPARE(json_proc.exitCode(), 0);
        const QJsonObject root = QJsonDocument::fromJson(json_proc.readAllStandardOutput()).object();
        QCOMPARE(root.value(QStringLiteral("bankCount")).toInt(), 1);
        QCOMPARE(root.value(QStringLiteral("banks")).toArray().size(), 1);
    }
}

void TestEntitiesExportAndCli::testEntityLayerScrollRegionWrapsContainedZones()
{
    using vchar64::MapEntity;
    using vchar64::MapEntityLayer;
    using vchar64::MapTriggerZone;

    // Non-square region (x in 2..8, y in 1..5; width 7, height 5) so width/height swaps fail.
    const QRect region(2, 1, 7, 5);
    MapEntityLayer layer;
    layer.entities.push_back(MapEntity { 8U, 5U, 1U, { 1U, 2U, 0U, 0U } }); // Inside, bottom-right.
    layer.entities.push_back(MapEntity { 0U, 0U, 2U, { 3U, 4U, 0U, 0U } }); // Outside.

    // Contained non-square zone flush with right and top edges (span_x=5, span_y=4).
    layer.zones.push_back(MapTriggerZone { 6U, 1U, 3U, 2U, 10U, QStringLiteral("RightEdge") });
    // Contained 1x1 zone flush with left and bottom edges.
    layer.zones.push_back(MapTriggerZone { 2U, 5U, 1U, 1U, 11U, QStringLiteral("Tiny") });
    // Full-span zone matching `region` exactly (span_x=1, span_y=1 -> stays pinned).
    layer.zones.push_back(MapTriggerZone { 2U, 1U, 7U, 5U, 12U, QStringLiteral("FullSpan") });
    // Partially overlapping zone (extends past left edge -> untouched).
    layer.zones.push_back(MapTriggerZone { 1U, 2U, 3U, 2U, 13U, QStringLiteral("Partial") });
    // Completely external zone (-> untouched).
    layer.zones.push_back(MapTriggerZone { 10U, 3U, 2U, 2U, 14U, QStringLiteral("External") });

    // Scroll right (+1, 0): flush-right 3x2 zone wraps to flush-left (x=2) as a rigid rectangle.
    layer.scrollRegion(region, 1, 0);
    QCOMPARE(layer.entities[0].x, uint16_t { 2U });
    QCOMPARE(layer.entities[0].y, uint16_t { 5U });
    QCOMPARE(layer.entities[1].x, uint16_t { 0U });
    QCOMPARE(layer.entities[1].y, uint16_t { 0U });

    QCOMPARE(layer.zones[0].x, uint16_t { 2U });
    QCOMPARE(layer.zones[0].y, uint16_t { 1U });
    QCOMPARE(layer.zones[0].width, uint16_t { 3U });
    QCOMPARE(layer.zones[0].height, uint16_t { 2U });
    QCOMPARE(layer.zones[1].x, uint16_t { 3U });
    QCOMPARE(layer.zones[1].y, uint16_t { 5U });
    QCOMPARE(layer.zones[2].x, uint16_t { 2U });
    QCOMPARE(layer.zones[2].y, uint16_t { 1U });
    QCOMPARE(layer.zones[3].x, uint16_t { 1U });
    QCOMPARE(layer.zones[3].y, uint16_t { 2U });
    QCOMPARE(layer.zones[4].x, uint16_t { 10U });
    QCOMPARE(layer.zones[4].y, uint16_t { 3U });

    // Scroll left (-1, 0): single-step inverse restores original X positions.
    layer.scrollRegion(region, -1, 0);
    QCOMPARE(layer.entities[0].x, uint16_t { 8U });
    QCOMPARE(layer.zones[0].x, uint16_t { 6U });
    QCOMPARE(layer.zones[0].y, uint16_t { 1U });
    QCOMPARE(layer.zones[1].x, uint16_t { 2U });
    QCOMPARE(layer.zones[2].x, uint16_t { 2U });

    // Scroll up (0, -1): flush-top 3x2 zone wraps to flush-bottom (y=4, occupying y=4..5).
    layer.scrollRegion(region, 0, -1);
    QCOMPARE(layer.entities[0].x, uint16_t { 8U });
    QCOMPARE(layer.entities[0].y, uint16_t { 4U });
    QCOMPARE(layer.zones[0].x, uint16_t { 6U });
    QCOMPARE(layer.zones[0].y, uint16_t { 4U });
    QCOMPARE(layer.zones[1].x, uint16_t { 2U });
    QCOMPARE(layer.zones[1].y, uint16_t { 4U });
    QCOMPARE(layer.zones[2].y, uint16_t { 1U });
    QCOMPARE(layer.zones[3].y, uint16_t { 2U });
    QCOMPARE(layer.zones[4].y, uint16_t { 3U });

    // Scroll down (0, +1): single-step inverse restores original Y positions.
    layer.scrollRegion(region, 0, 1);
    QCOMPARE(layer.entities[0].y, uint16_t { 5U });
    QCOMPARE(layer.zones[0].y, uint16_t { 1U });
    QCOMPARE(layer.zones[1].y, uint16_t { 5U });

    // End-to-end check through State::mapScroll + undo/redo.
    State state;
    state.setMapSize(QSize(12, 8));
    state.setMapEntityLayer(0, layer);
    state.mapScroll(region, 1, 0);
    QCOMPARE(state.entityLayer(0).zones[0].x, uint16_t { 2U });
    QCOMPARE(state.entityLayer(0).zones[3].x, uint16_t { 1U });
    QCOMPARE(state.entityLayer(0).zones[4].x, uint16_t { 10U });
    state.undo();
    QCOMPARE(state.entityLayer(0).zones[0].x, uint16_t { 6U });
    state.redo();
    QCOMPARE(state.entityLayer(0).zones[0].x, uint16_t { 2U });
}

void TestEntitiesExportAndCli::testCliNoRleNoBundleAndEarlyArgumentValidation()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Build a v6 project with persisted `rleCompressMap = true` and `bundleSingleFile = true`.
    State state;
    state.setMapSize(QSize(16, 8));
    QVERIFY(state.replaceMap(QSize(16, 8), State::MapBuffer(128U, uint16_t { 5U })));
    State::ExportProperties export_properties = state.exportProperties();
    export_properties.format = State::EXPORT_FORMAT_ASM;
    export_properties.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP);
    export_properties.rleCompressMap = true;
    export_properties.bundleSingleFile = true;
    state.setExportPropertiesDirect(export_properties);

    const QString project_path = temp_dir.filePath(QStringLiteral("persisted_xopt.vchar64proj"));
    QVERIFY(state.saveProject(project_path).isOk());

    // 1. P2-29: `--help` documents `--no-rle` and `--no-bundle`.
    {
        QProcess help_proc;
        help_proc.start(cli_path, { QStringLiteral("--help") });
        QVERIFY(help_proc.waitForFinished(10000));
        QCOMPARE(help_proc.exitCode(), 0);
        const QString help_text = QString::fromUtf8(help_proc.readAllStandardOutput());
        QVERIFY(help_text.contains(QStringLiteral("--no-rle")));
        QVERIFY(help_text.contains(QStringLiteral("--no-bundle")));
    }

    // 2. P2-29: `--no-rle` disables persisted RLE compression (raw map stays 128 B vs RLE < 128 B).
    {
        const QString default_rle_base = temp_dir.filePath(QStringLiteral("default_rle.bin"));
        QProcess default_proc;
        default_proc.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                default_rle_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("map"),
            });
        QVERIFY(default_proc.waitForFinished(10000));
        QCOMPARE(default_proc.exitCode(), 0);
        const QByteArray compressed_map = ReadWholeFile(temp_dir.filePath(QStringLiteral("default_rle-map.bin")));
        QVERIFY(compressed_map.size() > 0 && compressed_map.size() < 128);

        const QString no_rle_base = temp_dir.filePath(QStringLiteral("no_rle.bin"));
        QProcess no_rle_proc;
        no_rle_proc.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                no_rle_base,
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--sections"),
                QStringLiteral("map"),
                QStringLiteral("--no-rle"),
            });
        QVERIFY(no_rle_proc.waitForFinished(10000));
        QCOMPARE(no_rle_proc.exitCode(), 0);
        const QByteArray raw_map = ReadWholeFile(temp_dir.filePath(QStringLiteral("no_rle-map.bin")));
        QCOMPARE(raw_map.size(), 128);
        QCOMPARE(static_cast<uint8_t>(raw_map[0]), uint8_t { 5U });
        QCOMPARE(static_cast<uint8_t>(raw_map[127]), uint8_t { 5U });
    }

    // 3. P2-29: `--no-bundle` disables persisted single-file bundling so ASM emits per-section files.
    {
        const QString default_bundle_out = temp_dir.filePath(QStringLiteral("default_bundle.asm"));
        QProcess default_proc;
        default_proc.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                default_bundle_out,
                QStringLiteral("--format"),
                QStringLiteral("asm"),
                QStringLiteral("--sections"),
                QStringLiteral("charset,map"),
            });
        QVERIFY(default_proc.waitForFinished(10000));
        QCOMPARE(default_proc.exitCode(), 0);
        QVERIFY(QFile::exists(default_bundle_out));
        QVERIFY(!QFile::exists(temp_dir.filePath(QStringLiteral("default_bundle-map.asm"))));

        const QString no_bundle_out = temp_dir.filePath(QStringLiteral("no_bundle.asm"));
        QProcess no_bundle_proc;
        no_bundle_proc.start(
            cli_path,
            {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                no_bundle_out,
                QStringLiteral("--format"),
                QStringLiteral("asm"),
                QStringLiteral("--sections"),
                QStringLiteral("charset,map"),
                QStringLiteral("--no-bundle"),
            });
        QVERIFY(no_bundle_proc.waitForFinished(10000));
        QCOMPARE(no_bundle_proc.exitCode(), 0);
        QVERIFY(!QFile::exists(no_bundle_out));
        QVERIFY(QFile::exists(temp_dir.filePath(QStringLiteral("no_bundle-charset.asm"))));
        QVERIFY(QFile::exists(temp_dir.filePath(QStringLiteral("no_bundle-map.asm"))));
    }

    // 4. P2-29: contradictory `--rle`/`--no-rle` and `--bundle`/`--no-bundle` exit with code 2.
    {
        const std::array<QStringList, 2> conflicting_flags {
            QStringList {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                temp_dir.filePath(QStringLiteral("conflict_rle.bin")),
                QStringLiteral("--format"),
                QStringLiteral("raw"),
                QStringLiteral("--rle"),
                QStringLiteral("--no-rle"),
            },
            QStringList {
                QStringLiteral("export"),
                project_path,
                QStringLiteral("-o"),
                temp_dir.filePath(QStringLiteral("conflict_bundle.asm")),
                QStringLiteral("--format"),
                QStringLiteral("asm"),
                QStringLiteral("--bundle"),
                QStringLiteral("--no-bundle"),
            },
        };
        for (const QStringList& args : conflicting_flags) {
            QProcess process;
            process.start(cli_path, args);
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 2);
        }
    }

    // 5. P2-30: unknown subcommands, extra positional arguments, and missing/empty `--out`
    //    return exit code 2 BEFORE attempting to load the project file.
    {
        const QString missing_path = temp_dir.filePath(QStringLiteral("does_not_exist.vchar64proj"));
        const std::array<QStringList, 5> early_usage_errors {
            QStringList { QStringLiteral("bogus"), missing_path },
            QStringList { QStringLiteral("info"), project_path, QStringLiteral("extra_arg") },
            QStringList { QStringLiteral("info"), missing_path, QStringLiteral("extra_arg") },
            QStringList { QStringLiteral("export"), missing_path },
            QStringList { QStringLiteral("export"), missing_path, QStringLiteral("--out"), QStringLiteral("   ") },
        };
        for (const QStringList& args : early_usage_errors) {
            QProcess process;
            process.start(cli_path, args);
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 2);
        }
    }
}

QTEST_GUILESS_MAIN(TestEntitiesExportAndCli)
#include "tst_entities_export_and_cli.moc"
