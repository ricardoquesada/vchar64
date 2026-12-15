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

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "core/asmdialect.h"
#include "core/crtfilter.h"
#include "core/entitylayer.h"
#include "core/imageconverter.h"
#include "palette.h"
#include "preview/vicemonitorpreview.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"

namespace {

[[nodiscard]] QByteArray ReadAllFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return { };
    }
    return f.readAll();
}

} // namespace

class TestTier2Features : public QObject {
    Q_OBJECT

private slots:
    void testAsmDialectsMapOrderAndRle();
    void testEntityLayerCommandsAndExports();
    void testVariableMapsColorOverridesFlexiGridV6RoundTrip();
    void testSingleFileBundleAndDialectsExport();
    void testJsonKoalaArtStudioAndCtm9RoundTrip();
    void testPetsciiImageConversion();
    void testLuminanceVplAndCrtFilter();
    void testViceBinaryMonitorPackets();
    void testHeadlessCliEndToEnd();
};

void TestTier2Features::testAsmDialectsMapOrderAndRle()
{
    using namespace vchar64;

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
    const State::ExportProperties default_props;
    QCOMPARE(default_props.asmDialect, AsmDialect::k64tass);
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
    const std::vector<uint8_t> col_major = ReorderMapCells(
        row_major, QSize(4, 3), MapExportOrder::kColumnMajor, QSize(2, 2));
    const std::vector<uint8_t> expected_col = { 0, 4, 8, 1, 5, 9, 2, 6, 10, 3, 7, 11 };
    QCOMPARE(col_major, expected_col);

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
    const std::vector<uint8_t> empty_enc = EncodeRle(std::vector<uint8_t> { });
    QCOMPARE(empty_enc.size(), size_t { 1U });
    QCOMPARE(empty_enc[0], uint8_t { 0x00U });
    QVERIFY(DecodeRle(empty_enc.data(), empty_enc.size(), &decoded));
    QVERIFY(decoded.empty());

    // Truncated stream must fail cleanly.
    const std::array<uint8_t, 2> bad_rle = { 0x05U, 0x11U };
    QVERIFY(!DecodeRle(bad_rle.data(), bad_rle.size(), &decoded));
}

void TestTier2Features::testEntityLayerCommandsAndExports()
{
    using namespace vchar64;

    State state;
    state.setMapSize(QSize(16, 12));

    std::vector<EntityType> types = MakeDefaultEntityTypes();
    QVERIFY(types.size() >= 4U);
    QCOMPARE(types[0].macroIdentifier(), QStringLiteral("ENT_PLAYER"));
    state.setEntityTypes(types);
    QCOMPARE(state.entityTypes().size(), types.size());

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
    QCOMPARE(state.entityLayer(0).entities[0].x, uint16_t { 5U }); // 15 - 10 = 5
    QCOMPARE(state.entityLayer(0).entities[1].x, uint16_t { 13U }); // 15 - 2 = 13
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
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());
    const QString raw_path = tmp_dir.filePath(QStringLiteral("ents.raw"));
    const QString prg_path = tmp_dir.filePath(QStringLiteral("ents.prg"));
    const QString asm_path = tmp_dir.filePath(QStringLiteral("ents.asm"));
    const QString c_path = tmp_dir.filePath(QStringLiteral("ents.c"));

    const Result<qint64> raw_res = StateExport::saveEntitiesRaw(
        raw_path, layer, types, QSize(16, 12), QSize(8, 6), EntitySortOrder::kByX);
    QVERIFY(raw_res.isOk());
    const QByteArray raw_bytes = ReadAllFile(raw_path);
    QVERIFY(raw_bytes.size() > 10);

    const Result<qint64> prg_res = StateExport::saveEntitiesPRG(
        prg_path, layer, types, QSize(16, 12), QSize(8, 6), EntitySortOrder::kByX, 0x5C00U);
    QVERIFY(prg_res.isOk());
    const QByteArray prg_bytes = ReadAllFile(prg_path);
    QCOMPARE(prg_bytes.size(), raw_bytes.size() + 2);
    QCOMPARE(static_cast<uint8_t>(prg_bytes[0]), uint8_t { 0x00U });
    QCOMPARE(static_cast<uint8_t>(prg_bytes[1]), uint8_t { 0x5CU });

    const Result<qint64> asm_res = StateExport::saveEntitiesAsm(
        asm_path,
        layer,
        types,
        QSize(16, 12),
        QSize(8, 6),
        EntitySortOrder::kByX,
        QStringLiteral("level1_entities"),
        AsmDialect::kKickAssembler);
    QVERIFY(asm_res.isOk());
    const QString asm_text = QString::fromUtf8(ReadAllFile(asm_path));
    QVERIFY(asm_text.contains(QStringLiteral(".const ENT_PLAYER = $00")));
    QVERIFY(asm_text.contains(QStringLiteral("$ff")));
    QVERIFY(asm_text.contains(QStringLiteral("BossGate")));

    const Result<qint64> c_res = StateExport::saveEntitiesC(
        c_path,
        layer,
        types,
        QSize(16, 12),
        QSize(8, 6),
        EntitySortOrder::kByX,
        QStringLiteral("level1_entities"));
    QVERIFY(c_res.isOk());
    const QString c_text = QString::fromUtf8(ReadAllFile(c_path));
    QVERIFY(c_text.contains(QStringLiteral("#define ENT_PLAYER 0U")));
    QVERIFY(c_text.contains(QStringLiteral("level1_entities_zones")));
}

void TestTier2Features::testVariableMapsColorOverridesFlexiGridV6RoundTrip()
{
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());

    // 1. Default uniform project stays v5 for backwards compatibility.
    {
        State uniform_state;
        const QString v5_path = tmp_dir.filePath(QStringLiteral("uniform.vchar64proj"));
        QVERIFY(uniform_state.saveProject(v5_path).isOk());
        const QByteArray raw = ReadAllFile(v5_path);
        QVERIFY(raw.size() >= static_cast<qsizetype>(sizeof(StateImport::VChar64Header)));
        QCOMPARE(static_cast<uint8_t>(raw[5]), uint8_t { 5U });
    }

    // 2. Project with variable per-map sizes, per-map $D021-$D024 override, Flexi-Grid,
    //    entities, and extended export options saves as v6 and round-trips completely.
    State src;
    src.setColorForPen(State::PEN_BACKGROUND, 0);
    src.setColorForPen(State::PEN_MULTICOLOR1, 11);
    src.setColorForPen(State::PEN_MULTICOLOR2, 12);
    src.setMapSize(QSize(20, 12));
    src.mapPaint(QPoint(3, 4), 7, false);

    src.mapAdd();
    QCOMPARE(src.getMapIndex(), 1);
    src.setActiveMapSize(QSize(40, 15));
    QVERIFY(!src.hasUniformMapSizes());
    QCOMPARE(src.getMapSize(0), QSize(20, 12));
    QCOMPARE(src.getMapSize(1), QSize(40, 15));
    src.mapPaint(QPoint(35, 14), 19, false);

    // Undo/Redo active map resize preserves map 0 and map 1 independently.
    src.undo(); // undo paint
    src.undo(); // undo setActiveMapSize
    QVERIFY(src.hasUniformMapSizes());
    src.redo(); // redo setActiveMapSize
    src.redo(); // redo paint
    QCOMPARE(src.getMapSize(1), QSize(40, 15));
    QCOMPARE(src.getTileIndexFromMap(1, QPoint(35, 14)), 19);

    // Per-map $D021-$D024 color override on map 1.
    State::MapColorOverride ov;
    ov.enabled = true;
    ov.penColors = { 6U, 14U, 3U, 7U, 1U };
    src.setMapColorOverride(1, ov);
    QCOMPARE(src.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
    QCOMPARE(src.getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
    src.setMapIndex(0);
    QCOMPARE(src.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
    QCOMPARE(src.getGlobalColorForPen(State::PEN_MULTICOLOR1), 11);
    src.setMapIndex(1);
    QCOMPARE(src.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    // Flexi-Grid config.
    State::FlexiGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(10, 5);
    grid.showRoomIndices = true;
    src.setFlexiGrid(grid);

    // Entities & trigger zones on map 1.
    src.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer1;
    layer1.entities.push_back(vchar64::MapEntity { 12U, 7U, 1U, { 9U, 2U, 0U, 0U } });
    layer1.zones.push_back(vchar64::MapTriggerZone { 0U, 0U, 10U, 5U, 42U, QStringLiteral("RoomZero") });
    src.setMapEntityLayer(1, layer1);

    // Extended export properties.
    State::ExportProperties ep = src.getExportProperties();
    ep.asmDialect = vchar64::AsmDialect::kKickAssembler;
    ep.mapExportOrder = vchar64::MapExportOrder::kRoomSliced;
    ep.rleCompressMap = true;
    ep.bundleSingleFile = true;
    ep.entitySortOrder = vchar64::EntitySortOrder::kByRoom;
    ep.entitiesAddress = 0x5E00U;
    src.setExportProperties(ep);

    const QString v6_path = tmp_dir.filePath(QStringLiteral("tier2_v6.vchar64proj"));
    QVERIFY(src.saveProject(v6_path).isOk());

    const QByteArray v6_raw = ReadAllFile(v6_path);
    QCOMPARE(static_cast<uint8_t>(v6_raw[5]), uint8_t { 6U });

    State dst;
    const vchar64::Result<vchar64::ImportReport> load_res = dst.openFile(v6_path);
    QVERIFY2(load_res.isOk(), qPrintable(load_res.errorMessage()));

    QCOMPARE(dst.getMapCount(), 2);
    QCOMPARE(dst.getMapSize(0), QSize(20, 12));
    QCOMPARE(dst.getMapSize(1), QSize(40, 15));
    QCOMPARE(dst.getTileIndexFromMap(0, QPoint(3, 4)), 7);
    QCOMPARE(dst.getTileIndexFromMap(1, QPoint(35, 14)), 19);

    QVERIFY(!dst.mapColorOverride(0).enabled);
    QVERIFY(dst.mapColorOverride(1).enabled);
    QCOMPARE(dst.mapColorOverride(1).penColors, ov.penColors);
    dst.setMapIndex(1);
    QCOMPARE(dst.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    QCOMPARE(dst.flexiGrid(), grid);
    QCOMPARE(dst.entityTypes(), src.entityTypes());
    QCOMPARE(dst.entityLayer(1), layer1);

    const State::ExportProperties dst_ep = dst.getExportProperties();
    QCOMPARE(dst_ep.asmDialect, vchar64::AsmDialect::kKickAssembler);
    QCOMPARE(dst_ep.mapExportOrder, vchar64::MapExportOrder::kRoomSliced);
    QCOMPARE(dst_ep.rleCompressMap, true);
    QCOMPARE(dst_ep.bundleSingleFile, true);
    QCOMPARE(dst_ep.entitySortOrder, vchar64::EntitySortOrder::kByRoom);
    QCOMPARE(dst_ep.entitiesAddress, uint16_t { 0x5E00U });
}

void TestTier2Features::testSingleFileBundleAndDialectsExport()
{
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());

    State state;
    state.setMapSize(QSize(8, 4));
    state.mapPaint(QPoint(1, 2), 5, false);
    state.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 2U, 1U, 0U, { 1U, 2U, 0U, 0U } });
    state.setMapEntityLayer(0, layer);

    State::ExportProperties props = state.getExportProperties();
    props.features = static_cast<uint16_t>(
        State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_MAP | State::EXPORT_FEATURE_ENTITIES);
    props.asmDialect = vchar64::AsmDialect::kKickAssembler;
    props.mapExportOrder = vchar64::MapExportOrder::kColumnMajor;
    props.rleCompressMap = true;
    props.bundleSingleFile = true;
    props.entitySortOrder = vchar64::EntitySortOrder::kByX;

    const QString bundle_asm = tmp_dir.filePath(QStringLiteral("level_bundle.asm"));
    QVERIFY(state.exportAsm(bundle_asm, props).isOk());
    const QString asm_out = QString::fromUtf8(ReadAllFile(bundle_asm));
    QVERIFY(asm_out.contains(QStringLiteral("//")));
    QVERIFY(asm_out.contains(QStringLiteral(".const ENT_PLAYER = $00")));
    QVERIFY(asm_out.contains(QStringLiteral("charset:")));
    QVERIFY(asm_out.contains(QStringLiteral("map:")));
    QVERIFY(asm_out.contains(QStringLiteral("entities:")));

    // Verify ACME and DASM dialect syntax directives.
    props.asmDialect = vchar64::AsmDialect::kAcme;
    const QString acme_asm = tmp_dir.filePath(QStringLiteral("level_acme.asm"));
    QVERIFY(state.exportAsm(acme_asm, props).isOk());
    QVERIFY(QString::fromUtf8(ReadAllFile(acme_asm)).contains(QStringLiteral("!byte ")));

    props.asmDialect = vchar64::AsmDialect::kDasm;
    const QString dasm_asm = tmp_dir.filePath(QStringLiteral("level_dasm.asm"));
    QVERIFY(state.exportAsm(dasm_asm, props).isOk());
    QVERIFY(QString::fromUtf8(ReadAllFile(dasm_asm)).contains(QStringLiteral("    dc.b ")));

    // Single-file C17 bundle.
    const QString bundle_c = tmp_dir.filePath(QStringLiteral("level_bundle.c"));
    QVERIFY(state.exportC(bundle_c, props).isOk());
    const QString c_out = QString::fromUtf8(ReadAllFile(bundle_c));
    QVERIFY(c_out.contains(QStringLiteral("#include <stdint.h>")));
    QVERIFY(c_out.contains(QStringLiteral("#define ENT_PLAYER 0U")));
    QVERIFY(c_out.contains(QStringLiteral("charset")));
    QVERIFY(c_out.contains(QStringLiteral("map")));
    QVERIFY(c_out.contains(QStringLiteral("entities")));
}

void TestTier2Features::testJsonKoalaArtStudioAndCtm9RoundTrip()
{
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());

    // Build a 40x25 Bitmap Multicolor project with distinct pixels & colors.
    State bmp_mc;
    bmp_mc.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    bmp_mc.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    bmp_mc.setColorForPen(State::PEN_BACKGROUND, 6);
    bmp_mc.setMapSize(QSize(40, 25));
    bmp_mc.tilePaint(0, QPoint(0, 0), State::PEN_MULTICOLOR1, false);
    bmp_mc.tilePaint(0, QPoint(2, 1), State::PEN_MULTICOLOR2, false);
    bmp_mc.tilePaint(0, QPoint(4, 2), State::PEN_FOREGROUND, false);
    bmp_mc.colorMapPaint(QPoint(0, 0), 7);
    bmp_mc.screenColorMapPaint(QPoint(0, 0), 0x25U, 0xFFU);

    // 1. JSON export.
    const QString json_path = tmp_dir.filePath(QStringLiteral("project.json"));
    QVERIFY(StateExport::saveJson(bmp_mc, json_path).isOk());
    QJsonParseError json_err;
    const QJsonDocument doc = QJsonDocument::fromJson(ReadAllFile(json_path), &json_err);
    QCOMPARE(json_err.error, QJsonParseError::NoError);
    QVERIFY(doc.isObject());
    QCOMPARE(doc.object().value(QStringLiteral("maps")).toArray().size(), 1);

    // 2. Koala Painter (.koa) export & import round-trip.
    const QString koa_path = tmp_dir.filePath(QStringLiteral("pic.koa"));
    const vchar64::Result<qint64> koa_res = StateExport::saveKoala(bmp_mc, koa_path, 0x6000U);
    QVERIFY(koa_res.isOk());
    QCOMPARE(koa_res.value(), qint64 { 10003 });
    const vchar64::Result<KoalaBitmapData> koa_loaded = StateImport::loadKoala(koa_path);
    QVERIFY(koa_loaded.isOk());
    QCOMPARE(koa_loaded.value().loadAddress, uint16_t { 0x6000U });
    QCOMPARE(koa_loaded.value().backgroundColor, uint8_t { 6U });
    QCOMPARE(koa_loaded.value().screenRam[0], uint8_t { 0x25U });
    QCOMPARE(koa_loaded.value().colorRam[0], uint8_t { 7U });

    // 3. OCP Art Studio Advanced (.ocp) export & import round-trip.
    const QString ocp_path = tmp_dir.filePath(QStringLiteral("pic.ocp"));
    const vchar64::Result<qint64> ocp_res = StateExport::saveArtStudio(bmp_mc, ocp_path, true);
    QVERIFY(ocp_res.isOk());
    QCOMPARE(ocp_res.value(), qint64 { ArtStudioImageData::kAdvancedMcSize });
    const vchar64::Result<ArtStudioImageData> ocp_loaded = StateImport::loadArtStudio(ocp_path);
    QVERIFY(ocp_loaded.isOk());
    QVERIFY(ocp_loaded.value().multicolor);
    QCOMPARE(ocp_loaded.value().backgroundColor, uint8_t { 6U });
    QCOMPARE(ocp_loaded.value().screenRam[0], uint8_t { 0x25U });
    QCOMPARE(ocp_loaded.value().colorRam[0], uint8_t { 7U });

    State imported_ocp;
    QVERIFY(StateImport::importArtStudioIntoState(imported_ocp, ocp_loaded.value()).isOk());
    QCOMPARE(imported_ocp.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(imported_ocp.getMapSize(), QSize(40, 25));
    QCOMPARE(imported_ocp.getGlobalColorForPen(State::PEN_BACKGROUND), 6);

    // 4. OCP Art Studio Hi-Res (.art) export & import round-trip.
    State bmp_hr;
    bmp_hr.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    bmp_hr.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    bmp_hr.setMapSize(QSize(40, 25));
    bmp_hr.tilePaint(0, QPoint(0, 0), State::PEN_MULTICOLOR1, false);
    bmp_hr.screenColorMapPaint(QPoint(0, 0), 0x1EU, 0xFFU);

    const QString art_path = tmp_dir.filePath(QStringLiteral("pic.art"));
    const vchar64::Result<qint64> art_res = StateExport::saveArtStudio(bmp_hr, art_path, false);
    QVERIFY(art_res.isOk());
    QCOMPARE(art_res.value(), qint64 { ArtStudioImageData::kHiResFullSize });
    const vchar64::Result<ArtStudioImageData> art_loaded = StateImport::loadArtStudio(art_path);
    QVERIFY(art_loaded.isOk());
    QVERIFY(!art_loaded.value().multicolor);
    QCOMPARE(art_loaded.value().screenRam[0], uint8_t { 0x1EU });

    State imported_art;
    QVERIFY(StateImport::importArtStudioIntoState(imported_art, art_loaded.value()).isOk());
    QCOMPARE(imported_art.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
    QCOMPARE(imported_art.getMapSize(), QSize(40, 25));

    // 5. CharPad Pro CTM9 export & import round-trip (including Flexi-Grid, materials, tags, names).
    State ctm_src;
    ctm_src.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    ctm_src.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
    ctm_src.setColorForPen(State::PEN_BACKGROUND, 0);
    ctm_src.setColorForPen(State::PEN_MULTICOLOR1, 11);
    ctm_src.setColorForPen(State::PEN_MULTICOLOR2, 12);
    ctm_src.setMapSize(QSize(32, 24));
    ctm_src.mapPaint(QPoint(5, 6), 3, false);
    ctm_src.setCharMaterial(2, 9U);
    ctm_src.setTileTag(3, 77U);
    ctm_src.setTileName(3, QStringLiteral("BrickWall"));
    State::FlexiGridConfig fg;
    fg.enabled = true;
    fg.roomSize = QSize(16, 12);
    ctm_src.setFlexiGrid(fg);

    const QString ctm_path = tmp_dir.filePath(QStringLiteral("roundtrip.ctm"));
    const vchar64::Result<qint64> ctm_res = StateExport::saveCTM9(ctm_src, ctm_path);
    QVERIFY2(ctm_res.isOk(), qPrintable(ctm_res.errorMessage()));

    State ctm_dst;
    const vchar64::Result<vchar64::ImportReport> ctm_load = StateImport::loadCTM(ctm_dst, ctm_path);
    QVERIFY2(ctm_load.isOk(), qPrintable(ctm_load.errorMessage()));
    QCOMPARE(ctm_dst.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    QCOMPARE(ctm_dst.getMapSize(), QSize(32, 24));
    QCOMPARE(ctm_dst.getTileIndexFromMap(QPoint(5, 6)), 3);
    QCOMPARE(ctm_dst.getCharMaterial(2), uint8_t { 9U });
    QCOMPARE(ctm_dst.getTileTag(3), uint8_t { 77U });
    QCOMPARE(ctm_dst.getTileName(3), QStringLiteral("BrickWall"));
    QVERIFY(ctm_dst.flexiGrid().enabled);
    QCOMPARE(ctm_dst.flexiGrid().roomSize, QSize(16, 12));
}

void TestTier2Features::testPetsciiImageConversion()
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

    QImage img(16, 8, QImage::Format_ARGB32);
    const QColor c_black = Palette::getColor(0);
    const QColor c_white = Palette::getColor(1);
    const QColor c_red = Palette::getColor(2);
    img.fill(c_black);

    // Cell (0,0): solid white -> matches glyph 1, fg 1.
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            img.setPixelColor(x, y, c_white);
        }
    }
    // Cell (1,0): vertical stripes (0xAA = bits 7,5,3,1) in red -> matches glyph 3, fg 2.
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            img.setPixelColor(8 + x, y, (x % 2 == 0) ? c_red : c_black);
        }
    }

    vchar64::ImageConversionOptions opts;
    opts.scaleMode = vchar64::ImageScaleMode::kOriginal;
    opts.petsciiMode = true;
    opts.registerMode = vchar64::RegisterSelectionMode::kManual;
    opts.manualBgColors[0] = 0U;
    opts.customFixedCharset = fixed_charset;

    const vchar64::Result<vchar64::ImageConversionOutput> out = vchar64::convertImageToState(img, opts);
    QVERIFY2(out.isOk(), qPrintable(out.errorMessage()));
    QVERIFY(out.value().state != nullptr);

    const State& st = *out.value().state;
    QCOMPARE(st.characterMode(), State::CHARACTER_MODE_HIRES);
    QCOMPARE(st.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    QCOMPARE(st.getMapSize(), QSize(2, 1));
    QCOMPARE(st.getTileIndexFromMap(QPoint(0, 0)), 1);
    QCOMPARE(st.getColorFromMap(QPoint(0, 0)), 1);
    QCOMPARE(st.getTileIndexFromMap(QPoint(1, 0)), 3);
    QCOMPARE(st.getColorFromMap(QPoint(1, 0)), 2);
    QCOMPARE(st.charset(), fixed_charset);
}

void TestTier2Features::testLuminanceVplAndCrtFilter()
{
    // 1. Luminance order is a valid bijection over 0..15 from Black (0) to White (1).
    std::array<bool, Palette::kColorCount> seen { };
    for (int color_idx : Palette::kLuminanceOrder) {
        QVERIFY(color_idx >= 0 && color_idx < Palette::kColorCount);
        QVERIFY(!seen[static_cast<size_t>(color_idx)]);
        seen[static_cast<size_t>(color_idx)] = true;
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
    QString err;
    QVERIFY2(Palette::parseVpl(sample_vpl, &parsed_colors, &err), qPrintable(err));
    QCOMPARE(parsed_colors[2], QColor(0x88, 0x00, 0x00));
    QCOMPARE(parsed_colors[14], QColor(0x00, 0x88, 0xFF));

    // Malformed VPL must fail.
    QVERIFY(!Palette::parseVpl(QByteArray("00 00 00\nGG 00 00\n"), &parsed_colors, &err));

    Palette::setCustomPalette(parsed_colors);
    QVERIFY(Palette::hasCustomPalette());
    QVERIFY(Palette::activePalette() >= Palette::kPaletteCount);
    QCOMPARE(Palette::getColor(2), QColor(0x88, 0x00, 0x00));

    // Preset selection clears custom palette and retains kPaletteCount clamp behavior.
    Palette::setActivePalette(99);
    QVERIFY(!Palette::hasCustomPalette());
    QCOMPARE(Palette::activePalette(), static_cast<int>(Palette::COLODORE));
    Palette::setActivePalette(Palette::PEPTO);

    // 3. CRT / PAL filter blends horizontal chroma across sharp edge & darkens odd scanlines.
    QImage sharp(16, 8, QImage::Format_ARGB32);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 16; ++x) {
            sharp.setPixelColor(x, y, (x < 8) ? QColor(200, 40, 40) : QColor(40, 200, 200));
        }
    }
    vchar64::CrtFilterOptions crt_opts;
    crt_opts.enabled = true;
    crt_opts.palChromaBleed = true;
    crt_opts.scanlines = true;
    const QImage filtered = vchar64::ApplyCrtPalEffect(sharp, crt_opts);
    QCOMPARE(filtered.size(), sharp.size());
    // Boundary pixel x=7 should shift toward cyan compared to interior x=2.
    QVERIFY(filtered.pixelColor(7, 0).green() > filtered.pixelColor(2, 0).green());
    // Odd scanline y=1 should be darker than even scanline y=0.
    QVERIFY(filtered.pixelColor(2, 1).red() < filtered.pixelColor(2, 0).red());
}

void TestTier2Features::testViceBinaryMonitorPackets()
{
    const QByteArray payload("\x12\x34\x56", 3);
    const QByteArray pkt = ViceMonitorPreview::makeMemorySetPacket(0xD020U, payload, true, 7U);
    // 11-byte header + 8-byte memory-set header + 3 payload bytes = 22 bytes.
    QCOMPARE(pkt.size(), 22);
    QCOMPARE(static_cast<uint8_t>(pkt[0]), ViceMonitorPreview::kStxByte);
    QCOMPARE(static_cast<uint8_t>(pkt[1]), ViceMonitorPreview::kApiVersion);
    QCOMPARE(qFromLittleEndian<uint32_t>(pkt.constData() + 2), uint32_t { 11U });
    QCOMPARE(qFromLittleEndian<uint32_t>(pkt.constData() + 6), uint32_t { 7U });
    QCOMPARE(static_cast<uint8_t>(pkt[10]), ViceMonitorPreview::kCmdMemorySet);
    QCOMPARE(static_cast<uint8_t>(pkt[11]), uint8_t { 1U }); // sideEffects
    QCOMPARE(qFromLittleEndian<uint16_t>(pkt.constData() + 12), uint16_t { 0xD020U });
    QCOMPARE(qFromLittleEndian<uint16_t>(pkt.constData() + 14), uint16_t { 0xD022U });
    QCOMPARE(static_cast<uint8_t>(pkt[19]), uint8_t { 0x12U });
    QCOMPARE(static_cast<uint8_t>(pkt[21]), uint8_t { 0x56U });

    // Verify full sync packet generation across all 5 VIC-II modes.
    const std::array<State::CharacterMode, 5> all_modes = {
        State::CHARACTER_MODE_HIRES,
        State::CHARACTER_MODE_MULTICOLOR,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
    };
    for (State::CharacterMode mode : all_modes) {
        State st;
        st.setCharacterMode(mode);
        uint32_t req_id = 1U;
        const std::vector<QByteArray> frames = ViceMonitorPreview::buildFullSyncPackets(st, &req_id);
        QVERIFY(frames.size() >= 6U);
        QCOMPARE(req_id, static_cast<uint32_t>(1U + frames.size()));

        // Find the $D011 register frame and check BMM/ECM bits.
        bool found_d011 = false;
        for (const QByteArray& frame : frames) {
            const uint16_t addr = qFromLittleEndian<uint16_t>(frame.constData() + 12);
            if (addr == 0xD011U) {
                found_d011 = true;
                const uint8_t d011 = static_cast<uint8_t>(frame[19]);
                QCOMPARE((d011 & 0x20U) != 0U, State::isBitmapMode(mode));
                QCOMPARE((d011 & 0x40U) != 0U, mode == State::CHARACTER_MODE_EXTENDED_COLOR);
            }
        }
        QVERIFY(found_d011);
    }
}

void TestTier2Features::testHeadlessCliEndToEnd()
{
    const QString cli_path = QStringLiteral(VCHAR64_CLI_PATH);
    QVERIFY2(QFile::exists(cli_path), qPrintable(QStringLiteral("Missing CLI binary: ") + cli_path));

    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());

    State proj;
    proj.setMapSize(QSize(16, 10));
    proj.mapPaint(QPoint(2, 3), 9, false);
    proj.setEntityTypes(vchar64::MakeDefaultEntityTypes());
    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 4U, 5U, 1U, { 2U, 3U, 0U, 0U } });
    proj.setMapEntityLayer(0, layer);
    const QString proj_path = tmp_dir.filePath(QStringLiteral("sample.vchar64proj"));
    QVERIFY(proj.saveProject(proj_path).isOk());

    // 1. `vchar64-cli info --json`
    {
        QProcess proc;
        proc.start(cli_path, { QStringLiteral("info"), proj_path, QStringLiteral("--json") });
        QVERIFY(proc.waitForFinished(10000));
        QCOMPARE(proc.exitCode(), 0);
        const QJsonDocument info_doc = QJsonDocument::fromJson(proc.readAllStandardOutput());
        QVERIFY(info_doc.isObject());
        QCOMPARE(info_doc.object().value(QStringLiteral("mapCount")).toInt(), 1);
    }

    // 2. `vchar64-cli export --format asm --dialect kickasm --map-order column-major --rle --bundle`
    const QString asm_out = tmp_dir.filePath(QStringLiteral("cli_out.asm"));
    {
        QProcess proc;
        proc.start(
            cli_path,
            {
                QStringLiteral("export"),
                proj_path,
                QStringLiteral("-o"),
                asm_out,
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
        QVERIFY(proc.waitForFinished(10000));
        QCOMPARE(proc.exitCode(), 0);
        const QString text = QString::fromUtf8(ReadAllFile(asm_out));
        QVERIFY(text.contains(QStringLiteral(".const ENT_ENEMY = $01")));
        QVERIFY(text.contains(QStringLiteral("map:")));
    }

    // 3. `vchar64-cli export --format json` and `--format ctm9`
    const QString json_out = tmp_dir.filePath(QStringLiteral("cli_out.json"));
    const QString ctm_out = tmp_dir.filePath(QStringLiteral("cli_out.ctm"));
    {
        QProcess p_json;
        p_json.start(cli_path, { QStringLiteral("export"), proj_path, QStringLiteral("-o"), json_out, QStringLiteral("--format"), QStringLiteral("json") });
        QVERIFY(p_json.waitForFinished(10000));
        QCOMPARE(p_json.exitCode(), 0);
        QVERIFY(QJsonDocument::fromJson(ReadAllFile(json_out)).isObject());

        QProcess p_ctm;
        p_ctm.start(cli_path, { QStringLiteral("export"), proj_path, QStringLiteral("-o"), ctm_out, QStringLiteral("--format"), QStringLiteral("ctm9") });
        QVERIFY(p_ctm.waitForFinished(10000));
        QCOMPARE(p_ctm.exitCode(), 0);
        State reloaded;
        QVERIFY(StateImport::loadCTM(reloaded, ctm_out).isOk());
        QCOMPARE(reloaded.getTileIndexFromMap(QPoint(2, 3)), 9);
    }
}

QTEST_GUILESS_MAIN(TestTier2Features)
#include "tst_tier2_features.moc"
