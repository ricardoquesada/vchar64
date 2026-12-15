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
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "core/animation.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "utils.h"

class TestTier3Features : public QObject {
    Q_OBJECT

private slots:
    void testTileAnimationsAndPingPong();
    void testCharCycleAnimationsHrAndMc();
    void testHardwareProfilesAndPalettes();
    void testExpandedKeyMapsAndKmpFormat();
    void testStateUndoRedoAndV6RoundTrip();
    void testCliTier3Info();
    void testMaterialsTerrainsAndEntitiesWorkflowRegression();
};

void TestTier3Features::testTileAnimationsAndPingPong()
{
    vchar64::AnimationSet set;
    set.videoStandard = vchar64::VideoStandard::kNtsc60Hz;
    QCOMPARE(vchar64::VideoStandardFrameIntervalMs(vchar64::VideoStandard::kPal50Hz), 20);
    QCOMPARE(vchar64::VideoStandardFrameIntervalMs(vchar64::VideoStandard::kNtsc60Hz), 17);

    vchar64::TileAnimation water;
    water.name = QStringLiteral("Water");
    water.sourceTile = 10U;
    water.pingPong = false;
    water.frames = {
        { 10U, 2U },
        { 11U, 3U },
        { 12U, 1U },
    };
    set.tileAnimations.push_back(water);

    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 0ULL), uint16_t { 10U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 1ULL), uint16_t { 10U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 2ULL), uint16_t { 11U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 4ULL), uint16_t { 11U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 5ULL), uint16_t { 12U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 10U, 6ULL), uint16_t { 10U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 99U, 3ULL), uint16_t { 99U });

    vchar64::TileAnimation torch;
    torch.name = QStringLiteral("Torch");
    torch.sourceTile = 20U;
    torch.pingPong = true;
    torch.frames = {
        { 20U, 1U },
        { 21U, 1U },
        { 22U, 1U },
    };
    set.tileAnimations.push_back(torch);

    // Ping-pong sequence: 20, 21, 22, 21, 20, 21...
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 20U, 0ULL), uint16_t { 20U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 20U, 1ULL), uint16_t { 21U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 20U, 2ULL), uint16_t { 22U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 20U, 3ULL), uint16_t { 21U });
    QCOMPARE(vchar64::ResolveAnimatedTile(set, 20U, 4ULL), uint16_t { 20U });

    const QByteArray payload = vchar64::SerializeAnimationChunk(set);
    vchar64::AnimationSet decoded;
    QVERIFY(vchar64::DeserializeAnimationChunk(payload, &decoded));
    QCOMPARE(decoded, set);

    // Truncated payload must be rejected cleanly.
    vchar64::AnimationSet bad;
    QVERIFY(!vchar64::DeserializeAnimationChunk(payload.left(3), &bad));
}

void TestTier3Features::testCharCycleAnimationsHrAndMc()
{
    const std::array<uint8_t, 8> src { 0x81U, 0x42U, 0x24U, 0x18U, 0x18U, 0x24U, 0x42U, 0xC0U };

    vchar64::CharCycleAnimation down;
    down.charIndex = 5U;
    down.direction = vchar64::CycleDirection::kDown;
    down.intervalFrames = 2U;
    const std::array<uint8_t, 8> down1 = vchar64::EvaluateCycledCharGlyph(src.data(), down, 2ULL);
    QCOMPARE(down1[0], src[7]);
    QCOMPARE(down1[1], src[0]);

    vchar64::CharCycleAnimation up = down;
    up.direction = vchar64::CycleDirection::kUp;
    const std::array<uint8_t, 8> up1 = vchar64::EvaluateCycledCharGlyph(src.data(), up, 2ULL);
    QCOMPARE(up1[0], src[1]);
    QCOMPARE(up1[7], src[0]);

    // 1bpp Hi-Res rotate left by 1 bit: 0x81 -> 0x03.
    vchar64::CharCycleAnimation left_hr;
    left_hr.direction = vchar64::CycleDirection::kLeft;
    left_hr.intervalFrames = 1U;
    left_hr.multicolor = false;
    const std::array<uint8_t, 8> l_hr = vchar64::EvaluateCycledCharGlyph(src.data(), left_hr, 1ULL);
    QCOMPARE(l_hr[0], uint8_t { 0x03U });

    // 2bpp Multicolor rotate right by 2 bits: 0xC0 (11_00_00_00) -> 0x30 (00_11_00_00).
    vchar64::CharCycleAnimation right_mc;
    right_mc.direction = vchar64::CycleDirection::kRight;
    right_mc.intervalFrames = 1U;
    right_mc.multicolor = true;
    const std::array<uint8_t, 8> r_mc = vchar64::EvaluateCycledCharGlyph(src.data(), right_mc, 1ULL);
    QCOMPARE(r_mc[7], uint8_t { 0x30U });
}

void TestTier3Features::testHardwareProfilesAndPalettes()
{
    QCOMPARE(vchar64::AllHardwareProfiles().size(), size_t { 5U });

    const vchar64::HardwareProfile& atari = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kAtari8BitAntic);
    QVERIFY(atari.usesBit7ColorSelect);
    QCOMPARE(atari.nativePaletteSize, 128);
    QCOMPARE(atari.defaultCharsetSize, 128);
    QVERIFY(atari.nativeColor(0).isValid());
    QVERIFY(atari.nativeColor(127).isValid());

    const vchar64::HardwareProfile& ted = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kC16Plus4Ted);
    QCOMPARE(ted.nativePaletteSize, 121);
    QVERIFY(ted.nativeColor(120).isValid());

    const vchar64::HardwareProfile& vdc = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kC128Vdc);
    QCOMPARE(vdc.defaultScreenChars, QSize(80, 25));
    QCOMPARE(vdc.defaultCharsetSize, 512);

    const vchar64::HardwareProfile& zx = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kZxSpectrum);
    QCOMPARE(zx.defaultScreenChars, QSize(32, 24));
    QCOMPARE(QString::fromLatin1(zx.cpuFamily), QStringLiteral("Z80"));

    vchar64::HardwarePlatform parsed = vchar64::HardwarePlatform::kC64VicII;
    QVERIFY(vchar64::ParseHardwarePlatformName(QStringLiteral("atari"), &parsed));
    QCOMPARE(parsed, vchar64::HardwarePlatform::kAtari8BitAntic);
    QVERIFY(vchar64::ParseHardwarePlatformName(QStringLiteral("zx"), &parsed));
    QCOMPARE(parsed, vchar64::HardwarePlatform::kZxSpectrum);

    const QByteArray chunk = vchar64::SerializeHardwareProfileChunk(vchar64::HardwarePlatform::kC16Plus4Ted);
    vchar64::HardwarePlatform decoded = vchar64::HardwarePlatform::kC64VicII;
    QVERIFY(vchar64::DeserializeHardwareProfileChunk(chunk, &decoded));
    QCOMPARE(decoded, vchar64::HardwarePlatform::kC16Plus4Ted);
}

void TestTier3Features::testExpandedKeyMapsAndKmpFormat()
{
    vchar64::KeyMapConfig cfg;
    cfg.preset = vchar64::KeyMapPreset::kAsciiIdentity;
    QCOMPARE(vchar64::MapAsciiWithKeyMap(cfg, static_cast<uint8_t>('A')), uint8_t { 65U });

    cfg.preset = vchar64::KeyMapPreset::kC64LowerScreen;
    // Lowercase 'a' maps to screen code 1, uppercase 'A' maps to screen code 65.
    QCOMPARE(vchar64::MapAsciiWithKeyMap(cfg, static_cast<uint8_t>('a')), uint8_t { 1U });
    QCOMPARE(vchar64::MapAsciiWithKeyMap(cfg, static_cast<uint8_t>('A')), uint8_t { 65U });

    cfg.preset = vchar64::KeyMapPreset::kUserCustom;
    cfg.customTable = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64UpperScreen);
    cfg.customTable[static_cast<size_t>('Z')] = 0x7FU;

    // State + utilsAsciiToScreenCode integration.
    State state;
    state.setKeyMapConfig(cfg);
    QCOMPARE(utilsAsciiToScreenCode(&state, static_cast<quint8>('Z')), quint8 { 0x7FU });

    // .kmp text round-trip.
    const QByteArray kmp_text = vchar64::FormatKeyMapText(cfg);
    vchar64::KeyMapConfig parsed_kmp;
    QString err;
    QVERIFY2(vchar64::ParseKeyMapText(kmp_text, &parsed_kmp, &err), qPrintable(err));
    QCOMPARE(parsed_kmp.customTable[static_cast<size_t>('Z')], uint8_t { 0x7FU });

    // Binary KMAP chunk round-trip.
    const QByteArray chunk = vchar64::SerializeKeyMapChunk(cfg);
    vchar64::KeyMapConfig decoded_cfg;
    QVERIFY(vchar64::DeserializeKeyMapChunk(chunk, &decoded_cfg));
    QCOMPARE(decoded_cfg, cfg);
}

void TestTier3Features::testStateUndoRedoAndV6RoundTrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Default project remains v5 for 100% backward compatibility.
    State default_state;
    const QString v5_path = tmp.filePath(QStringLiteral("default_v5.vchar64proj"));
    const auto v5_save = StateExport::saveVChar64(default_state, v5_path);
    QVERIFY2(v5_save.isOk(), qPrintable(v5_save.errorMessage()));
    QFile v5_file(v5_path);
    QVERIFY(v5_file.open(QIODevice::ReadOnly));
    const QByteArray v5_hdr = v5_file.read(6);
    QCOMPARE(static_cast<uint8_t>(v5_hdr[5]), uint8_t { 5U });

    // 2. Populate all Tier 3 state models with undo/redo verification.
    State state;
    vchar64::AnimationSet anims;
    anims.videoStandard = vchar64::VideoStandard::kNtsc60Hz;
    anims.tileAnimations.push_back(vchar64::TileAnimation { QStringLiteral("Wave"), 2U, { { 2U, 4U }, { 3U, 4U } }, true });
    anims.charCycles.push_back(vchar64::CharCycleAnimation { QStringLiteral("Fall"), 7U, vchar64::CycleDirection::kDown, 3U, false });
    state.setAnimationSet(anims);
    QCOMPARE(state.animationSet(), anims);
    state.undo();
    QVERIFY(!state.hasAnimations());
    state.redo();
    QCOMPARE(state.animationSet(), anims);

    state.setHardwarePlatform(vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    state.undo();
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kC64VicII);
    state.redo();
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);

    vchar64::KeyMapConfig km;
    km.preset = vchar64::KeyMapPreset::kPetsciiUnshifted;
    km.customTable = vchar64::BuildKeyMapPresetTable(km.preset);
    state.setKeyMapConfig(km);
    QCOMPARE(state.keyMapConfig(), km);

    // 3. Full v6 .vchar64proj round-trip.
    const QString v6_path = tmp.filePath(QStringLiteral("tier3_v6.vchar64proj"));
    const auto v6_save = StateExport::saveVChar64(state, v6_path);
    QVERIFY2(v6_save.isOk(), qPrintable(v6_save.errorMessage()));

    State reloaded;
    const auto v6_load = StateImport::loadVChar64(reloaded, v6_path);
    QVERIFY2(v6_load.isOk(), qPrintable(v6_load.errorMessage()));
    QCOMPARE(reloaded.animationSet(), anims);
    QCOMPARE(reloaded.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(reloaded.keyMapConfig(), km);
}

void TestTier3Features::testCliTier3Info()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    State state;
    state.setHardwarePlatform(vchar64::HardwarePlatform::kC128Vdc);

    const QString proj_path = tmp.filePath(QStringLiteral("cli_tier3.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, proj_path).isOk());

    // 1. vchar64-cli info --json
    QProcess info_proc;
    info_proc.start(QStringLiteral(VCHAR64_CLI_PATH), { QStringLiteral("info"), proj_path, QStringLiteral("--json") });
    QVERIFY(info_proc.waitForFinished(10000));
    QCOMPARE(info_proc.exitCode(), 0);
    const QJsonObject info_obj = QJsonDocument::fromJson(info_proc.readAllStandardOutput()).object();
    QCOMPARE(info_obj.value(QStringLiteral("hardwareProfile")).toString(), QStringLiteral("vdc"));
}

void TestTier3Features::testMaterialsTerrainsAndEntitiesWorkflowRegression()
{
    // 1. Materials end-to-end: default palette names + per-char material assignment + ASM export.
    State state;
    QCOMPARE(state.materialPalette().nameForId(1), QStringLiteral("Solid"));
    QCOMPARE(state.materialPalette().nameForId(2), QStringLiteral("Platform"));
    QCOMPARE(state.materialPalette().nameForId(3), QStringLiteral("Hazard"));
    QCOMPARE(state.materialPalette().nameForId(4), QStringLiteral("Water"));
    QCOMPARE(state.materialPalette().nameForId(5), QStringLiteral("Ladder"));
    state.setCharMaterial(65, 1U);
    QCOMPARE(state.getCharMaterial(65), uint8_t { 1U });
    state.undo();
    QCOMPARE(state.getCharMaterial(65), uint8_t { 0U });
    state.redo();
    QCOMPARE(state.getCharMaterial(65), uint8_t { 1U });

    // 3. Terrains end-to-end: untagged set returns no updates; tagged Edge-4 set updates neighbors + erases.
    vchar64::TerrainSet untagged;
    untagged.name = QStringLiteral("Empty");
    untagged.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(72, 199, 116) });
    const std::vector<uint16_t> empty_map(16U, 0U);
    QVERIFY(vchar64::ComputeTerrainPaintUpdates(empty_map, QSize(4, 4), 256, untagged, QPoint(1, 1), 1U, false).empty());

    vchar64::TerrainSet edge_set = untagged;
    edge_set.matchType = vchar64::TerrainMatchType::kEdge4;
    edge_set.emptyTile = 0U;
    edge_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } }; // isolated
    edge_set.tileMasks[11U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 0U } }; // E
    edge_set.tileMasks[12U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 1U } }; // W
    std::vector<uint16_t> map(16U, 0U);
    const auto u1 = vchar64::ComputeTerrainPaintUpdates(map, QSize(4, 4), 256, edge_set, QPoint(1, 1), 1U, false);
    QCOMPARE(u1.size(), size_t { 1U });
    QCOMPARE(u1[0].tileIndex, uint16_t { 10U });
    map[1U * 4U + 1U] = u1[0].tileIndex;

    // Painting immediately East upgrades (1,1) -> E-connected (11) and (2,1) -> W-connected (12).
    const auto u2 = vchar64::ComputeTerrainPaintUpdates(map, QSize(4, 4), 256, edge_set, QPoint(2, 1), 1U, false);
    QCOMPARE(u2.size(), size_t { 2U });
    for (const vchar64::TerrainCellUpdate& upd : u2) {
        map[static_cast<size_t>(upd.coord.y()) * 4U + static_cast<size_t>(upd.coord.x())] = upd.tileIndex;
    }
    QCOMPARE(map[1U * 4U + 1U], uint16_t { 11U });
    QCOMPARE(map[1U * 4U + 2U], uint16_t { 12U });

    // Erasing (2,1) restores (2,1) -> emptyTile (0) and (1,1) -> isolated (10).
    const auto u3 = vchar64::ComputeTerrainPaintUpdates(map, QSize(4, 4), 256, edge_set, QPoint(2, 1), 0U, true);
    for (const vchar64::TerrainCellUpdate& upd : u3) {
        map[static_cast<size_t>(upd.coord.y()) * 4U + static_cast<size_t>(upd.coord.x())] = upd.tileIndex;
    }
    QCOMPARE(map[1U * 4U + 1U], uint16_t { 10U });
    QCOMPARE(map[1U * 4U + 2U], uint16_t { 0U });

    // 4. Entities & Trigger Zones end-to-end: wide-map ASM export emits 16-bit .word for zones too.
    QTemporaryDir ent_tmp;
    QVERIFY(ent_tmp.isValid());
    vchar64::MapEntityLayer wide_layer;
    wide_layer.entities.push_back(vchar64::MapEntity { 300U, 12U, 1U, { 5U, 9U, 0U, 0U } });
    wide_layer.zones.push_back(vchar64::MapTriggerZone { 280U, 10U, 300U, 18U, 4U, QStringLiteral("BOSS_ROOM") });
    const std::vector<vchar64::EntityType> ent_types = vchar64::MakeDefaultEntityTypes();
    const QString wide_asm_path = ent_tmp.filePath(QStringLiteral("wide_entities.asm"));
    const auto wide_res = StateExport::saveEntitiesAsm(
        wide_asm_path,
        wide_layer,
        ent_types,
        QSize(600, 32),
        QSize(40, 25),
        vchar64::EntitySortOrder::kByX,
        QStringLiteral("level_ent"),
        vchar64::AsmDialect::kKickAssembler);
    QVERIFY2(wide_res.isOk(), qPrintable(wide_res.errorMessage()));
    QFile wide_asm_file(wide_asm_path);
    QVERIFY(wide_asm_file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString wide_asm = QString::fromUtf8(wide_asm_file.readAll());
    QVERIFY(wide_asm.contains(QStringLiteral(".word $012c, $000c")));
    QVERIFY(wide_asm.contains(QStringLiteral(".word $0118, $000a, $012c, $0012")));
    QVERIFY(wide_asm.contains(QStringLiteral(".byte $04\t// BOSS_ROOM")));
}

QTEST_GUILESS_MAIN(TestTier3Features)
#include "tst_tier3_features.moc"
