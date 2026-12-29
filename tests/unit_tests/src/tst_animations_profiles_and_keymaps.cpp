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
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QProcess>
#include <QScopeGuard>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include "core/animation.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "utils.h"

class TestAnimationsProfilesAndKeymaps : public QObject {
    Q_OBJECT

private slots:
    void testTileAnimationsAndPingPong();
    void testCharCycleAnimationsHrAndMc();
    void testHardwareProfilesAndPalettes();
    void testExpandedKeyMapsAndKmpFormat();
    void testStateUndoRedoAndV6RoundTrip();
    void testCliTier3Info();
    void testMaterialsTerrainsAndEntitiesWorkflowRegression();
    void testKmpParserEqualsLiteralAndRejectsNonAsciiQuotedTokens();
};

void TestAnimationsProfilesAndKeymaps::testTileAnimationsAndPingPong()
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

void TestAnimationsProfilesAndKeymaps::testCharCycleAnimationsHrAndMc()
{
    static constexpr std::array<uint8_t, 8> kSourceGlyph = {
        0x81U,
        0x42U,
        0x24U,
        0x18U,
        0x18U,
        0x24U,
        0x42U,
        0xC0U,
    };

    vchar64::CharCycleAnimation down;
    down.charIndex = 5U;
    down.direction = vchar64::CycleDirection::kDown;
    down.intervalFrames = 2U;
    const std::array<uint8_t, 8> shifted_down = vchar64::EvaluateCycledCharGlyph(kSourceGlyph.data(), down, 2ULL);
    QCOMPARE(shifted_down[0], kSourceGlyph[7]);
    QCOMPARE(shifted_down[1], kSourceGlyph[0]);

    vchar64::CharCycleAnimation up = down;
    up.direction = vchar64::CycleDirection::kUp;
    const std::array<uint8_t, 8> shifted_up = vchar64::EvaluateCycledCharGlyph(kSourceGlyph.data(), up, 2ULL);
    QCOMPARE(shifted_up[0], kSourceGlyph[1]);
    QCOMPARE(shifted_up[7], kSourceGlyph[0]);

    // 1bpp Hi-Res rotate left by 1 bit: 0x81 -> 0x03.
    vchar64::CharCycleAnimation left_hires;
    left_hires.direction = vchar64::CycleDirection::kLeft;
    left_hires.intervalFrames = 1U;
    left_hires.multicolor = false;
    const std::array<uint8_t, 8> rotated_left_hires = vchar64::EvaluateCycledCharGlyph(kSourceGlyph.data(), left_hires, 1ULL);
    QCOMPARE(rotated_left_hires[0], uint8_t { 0x03U });

    // 2bpp Multicolor rotate right by 2 bits: 0xC0 (11_00_00_00) -> 0x30 (00_11_00_00).
    vchar64::CharCycleAnimation right_multicolor;
    right_multicolor.direction = vchar64::CycleDirection::kRight;
    right_multicolor.intervalFrames = 1U;
    right_multicolor.multicolor = true;
    const std::array<uint8_t, 8> rotated_right_multicolor
        = vchar64::EvaluateCycledCharGlyph(kSourceGlyph.data(), right_multicolor, 1ULL);
    QCOMPARE(rotated_right_multicolor[7], uint8_t { 0x30U });
}

void TestAnimationsProfilesAndKeymaps::testHardwareProfilesAndPalettes()
{
    // Verify C64 VIC-II profile uses a fixed canonical Pepto RGB table and is immune to
    // any active custom palette loaded in Palette before/during GetHardwareProfile().
    const int saved_palette = Palette::activePalette();
    const bool had_custom = Palette::hasCustomPalette();
    std::array<QColor, Palette::kColorCount> saved_colors { };
    for (int i = 0; i < Palette::kColorCount; ++i) {
        saved_colors[static_cast<size_t>(i)] = Palette::getColor(i);
    }
    const auto restore_palette = qScopeGuard([&]() {
        if (had_custom) {
            Palette::setCustomPalette(saved_colors);
        } else {
            Palette::setActivePalette(saved_palette);
        }
    });

    std::array<QColor, Palette::kColorCount> sentinel_palette { };
    sentinel_palette.fill(QColor(0x12, 0x34, 0x56));
    Palette::setCustomPalette(sentinel_palette);

    const vchar64::HardwareProfile& c64 = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kC64VicII);
    QCOMPARE(c64.previewPalette16[0], QColor(0x00, 0x00, 0x00));
    QCOMPARE(c64.previewPalette16[1], QColor(0xFF, 0xFF, 0xFF));
    QCOMPARE(c64.previewPalette16[2], QColor(0x68, 0x37, 0x2B));
    QCOMPARE(c64.previewPalette16[6], QColor(0x35, 0x28, 0x79));

    QCOMPARE(vchar64::AllHardwareProfiles().size(), size_t { 5U });

    const vchar64::HardwareProfile& atari = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kAtari8BitAntic);
    QVERIFY(atari.usesBit7ColorSelect);
    QCOMPARE(atari.nativePaletteSize, 128);
    QCOMPARE(atari.defaultCharsetSize, 128);
    QVERIFY(atari.previewPalette16[0].isValid());
    QVERIFY(atari.previewPalette16[15].isValid());

    const vchar64::HardwareProfile& ted = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kC16Plus4Ted);
    QCOMPARE(ted.nativePaletteSize, 121);
    QVERIFY(ted.previewPalette16[15].isValid());

    const vchar64::HardwareProfile& vdc = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kC128Vdc);
    QCOMPARE(vdc.defaultScreenChars, QSize(80, 25));
    QCOMPARE(vdc.defaultCharsetSize, 512);

    const vchar64::HardwareProfile& zx = vchar64::GetHardwareProfile(vchar64::HardwarePlatform::kZxSpectrum);
    QCOMPARE(zx.defaultScreenChars, QSize(32, 24));
    QCOMPARE(QString::fromLatin1(zx.cpuFamily), QStringLiteral("Z80"));

    const QByteArray chunk = vchar64::SerializeHardwareProfileChunk(vchar64::HardwarePlatform::kC16Plus4Ted);
    vchar64::HardwarePlatform decoded = vchar64::HardwarePlatform::kC64VicII;
    QVERIFY(vchar64::DeserializeHardwareProfileChunk(chunk, &decoded));
    QCOMPARE(decoded, vchar64::HardwarePlatform::kC16Plus4Ted);

    // [106] Reject truncated (< 2 bytes) and trailing-byte (> 2 bytes) payloads.
    QByteArray with_trailing = chunk;
    with_trailing.append('\x00');
    QVERIFY(!vchar64::DeserializeHardwareProfileChunk(with_trailing, &decoded));
    QVERIFY(!vchar64::DeserializeHardwareProfileChunk(chunk.left(1), &decoded));
}

void TestAnimationsProfilesAndKeymaps::testExpandedKeyMapsAndKmpFormat()
{
    vchar64::KeyMapConfig keymap_config;
    keymap_config.preset = vchar64::KeyMapPreset::kAsciiIdentity;
    QCOMPARE(vchar64::MapAsciiWithKeyMap(keymap_config, static_cast<uint8_t>('A')), uint8_t { 65U });

    keymap_config.preset = vchar64::KeyMapPreset::kC64LowerScreen;
    // Lowercase 'a' maps to screen code 1, uppercase 'A' maps to screen code 65.
    QCOMPARE(vchar64::MapAsciiWithKeyMap(keymap_config, static_cast<uint8_t>('a')), uint8_t { 1U });
    QCOMPARE(vchar64::MapAsciiWithKeyMap(keymap_config, static_cast<uint8_t>('A')), uint8_t { 65U });

    keymap_config.preset = vchar64::KeyMapPreset::kUserCustom;
    keymap_config.customTable = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64UpperScreen);
    keymap_config.customTable[static_cast<size_t>('Z')] = 0x7FU;

    // State + utilsAsciiToScreenCode integration.
    State state;
    state.setKeyMapConfig(keymap_config);
    QCOMPARE(utilsAsciiToScreenCode(&state, static_cast<quint8>('Z')), quint8 { 0x7FU });

    // .kmp text round-trip.
    const QByteArray kmp_text = vchar64::FormatKeyMapText(keymap_config);
    vchar64::KeyMapConfig parsed_kmp;
    QString error_message;
    QVERIFY2(vchar64::ParseKeyMapText(kmp_text, &parsed_kmp, &error_message), qPrintable(error_message));
    QCOMPARE(parsed_kmp.customTable[static_cast<size_t>('Z')], uint8_t { 0x7FU });

    // Binary KMAP chunk round-trip.
    const QByteArray chunk = vchar64::SerializeKeyMapChunk(keymap_config);
    vchar64::KeyMapConfig decoded_config;
    QVERIFY(vchar64::DeserializeKeyMapChunk(chunk, &decoded_config));
    QCOMPARE(decoded_config, keymap_config);
}

void TestAnimationsProfilesAndKeymaps::testStateUndoRedoAndV6RoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Default project writes v6 with zero v6_flags (no trailing metadata chunks).
    State default_state;
    const QString default_path = temp_dir.filePath(QStringLiteral("default_v6.vchar64proj"));
    const vchar64::Result<qint64> default_save_result = StateExport::saveVChar64(default_state, default_path);
    QVERIFY2(default_save_result.isOk(), qPrintable(default_save_result.errorMessage()));
    QFile default_file(default_path);
    QVERIFY(default_file.open(QIODevice::ReadOnly));
    const QByteArray default_header = default_file.read(48);
    QCOMPARE(default_header.size(), 48);
    QCOMPARE(static_cast<uint8_t>(default_header[5]), uint8_t { 6U });
    QCOMPARE(static_cast<uint8_t>(default_header[45]), uint8_t { 0U });

    // 2. Populate all Tier 3 state models with undo/redo verification.
    State state;
    vchar64::AnimationSet animations;
    animations.videoStandard = vchar64::VideoStandard::kNtsc60Hz;
    animations.tileAnimations.push_back(vchar64::TileAnimation { QStringLiteral("Wave"), 2U, { { 2U, 4U }, { 3U, 4U } }, true });
    animations.charCycles.push_back(vchar64::CharCycleAnimation { QStringLiteral("Fall"), 7U, vchar64::CycleDirection::kDown, 3U, false });
    state.setAnimationSet(animations);
    QCOMPARE(state.animationSet(), animations);
    state.undo();
    QVERIFY(!state.hasAnimations());
    state.redo();
    QCOMPARE(state.animationSet(), animations);

    state.setHardwarePlatform(vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
    state.undo();
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kC64VicII);
    QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    state.redo();
    QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

    // Bidirectional SetKeyMapConfigCommand::undo() / redo() with _keyboardMapping restoration.
    {
        State keymap_state;
        vchar64::KeyMapConfig lower_cfg;
        lower_cfg.preset = vchar64::KeyMapPreset::kC64LowerScreen;
        lower_cfg.customTable = vchar64::BuildKeyMapPresetTable(lower_cfg.preset);
        keymap_state.setKeyMapConfig(lower_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);

        vchar64::KeyMapConfig atari_cfg;
        atari_cfg.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        atari_cfg.customTable = vchar64::BuildKeyMapPresetTable(atari_cfg.preset);
        keymap_state.setKeyMapConfig(atari_cfg);
        QCOMPARE(keymap_state.keyMapConfig(), atari_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

        keymap_state.undo();
        QCOMPARE(keymap_state.keyMapConfig(), lower_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
        keymap_state.redo();
        QCOMPARE(keymap_state.keyMapConfig(), atari_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);

        // Reverse direction: kAtari8BitInternal -> kC64UpperScreen -> undo -> redo.
        vchar64::KeyMapConfig upper_cfg;
        upper_cfg.preset = vchar64::KeyMapPreset::kC64UpperScreen;
        upper_cfg.customTable = vchar64::BuildKeyMapPresetTable(upper_cfg.preset);
        keymap_state.setKeyMapConfig(upper_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);

        keymap_state.undo();
        QCOMPARE(keymap_state.keyMapConfig(), atari_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        keymap_state.redo();
        QCOMPARE(keymap_state.keyMapConfig(), upper_cfg);
        QCOMPARE(keymap_state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    }

    vchar64::KeyMapConfig keymap_config;
    keymap_config.preset = vchar64::KeyMapPreset::kPetsciiUnshifted;
    keymap_config.customTable = vchar64::BuildKeyMapPresetTable(keymap_config.preset);
    state.setKeyMapConfig(keymap_config);
    QCOMPARE(state.keyMapConfig(), keymap_config);
    state.undo();
    QVERIFY(state.keyMapConfig().isDefault());
    state.redo();
    QCOMPARE(state.keyMapConfig(), keymap_config);

    // 3. Full v6 .vchar64proj round-trip.
    const QString v6_path = temp_dir.filePath(QStringLiteral("tier3_v6.vchar64proj"));
    const vchar64::Result<qint64> v6_save_result = StateExport::saveVChar64(state, v6_path);
    QVERIFY2(v6_save_result.isOk(), qPrintable(v6_save_result.errorMessage()));

    State reloaded;
    const vchar64::Result<vchar64::ImportReport> v6_load_result = StateImport::loadVChar64(reloaded, v6_path);
    QVERIFY2(v6_load_result.isOk(), qPrintable(v6_load_result.errorMessage()));
    QCOMPARE(reloaded.animationSet(), animations);
    QCOMPARE(reloaded.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(reloaded.keyMapConfig(), keymap_config);
}

void TestAnimationsProfilesAndKeymaps::testCliTier3Info()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setHardwarePlatform(vchar64::HardwarePlatform::kC128Vdc);

    const QString project_path = temp_dir.filePath(QStringLiteral("cli_tier3.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, project_path).isOk());

    // 1. `vchar64-cli info --json`.
    QProcess info_process;
    info_process.start(QStringLiteral(VCHAR64_CLI_PATH), { QStringLiteral("info"), project_path, QStringLiteral("--json") });
    QVERIFY(info_process.waitForFinished(10000));
    QCOMPARE(info_process.exitCode(), 0);
    const QJsonObject info_object = QJsonDocument::fromJson(info_process.readAllStandardOutput()).object();
    QCOMPARE(info_object.value(QStringLiteral("hardwareProfile")).toString(), QStringLiteral("vdc"));
}

void TestAnimationsProfilesAndKeymaps::testMaterialsTerrainsAndEntitiesWorkflowRegression()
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

    // 2. Terrains end-to-end: untagged set returns no updates; tagged Edge-4 set updates neighbors + erases.
    vchar64::TerrainSet untagged;
    untagged.name = QStringLiteral("Empty");
    untagged.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(72, 199, 116) });
    const std::vector<uint16_t> empty_map(16U, 0U);
    QVERIFY(vchar64::ComputeTerrainPaintUpdates(empty_map, QSize(4, 4), 256, untagged, QPoint(1, 1), 1U, false).empty());

    vchar64::TerrainSet edge_set = untagged;
    edge_set.matchType = vchar64::TerrainMatchType::kEdge4;
    edge_set.emptyTile = 0U;
    edge_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } }; // Isolated.
    edge_set.tileMasks[11U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 0U } }; // East.
    edge_set.tileMasks[12U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 1U } }; // West.
    std::vector<uint16_t> map(16U, 0U);
    const std::vector<vchar64::TerrainCellUpdate> initial_updates = vchar64::ComputeTerrainPaintUpdates(
        map, QSize(4, 4), 256, edge_set, QPoint(1, 1), 1U, false);
    QCOMPARE(initial_updates.size(), size_t { 1U });
    QCOMPARE(initial_updates[0].tileIndex, uint16_t { 10U });
    map[1U * 4U + 1U] = initial_updates[0].tileIndex;

    // Painting immediately East upgrades (1,1) -> E-connected (11) and (2,1) -> W-connected (12).
    const std::vector<vchar64::TerrainCellUpdate> east_updates = vchar64::ComputeTerrainPaintUpdates(
        map, QSize(4, 4), 256, edge_set, QPoint(2, 1), 1U, false);
    QCOMPARE(east_updates.size(), size_t { 2U });
    for (const vchar64::TerrainCellUpdate& update : east_updates) {
        map[static_cast<size_t>(update.coord.y()) * 4U + static_cast<size_t>(update.coord.x())] = update.tileIndex;
    }
    QCOMPARE(map[1U * 4U + 1U], uint16_t { 11U });
    QCOMPARE(map[1U * 4U + 2U], uint16_t { 12U });

    // Erasing (2,1) restores (2,1) -> emptyTile (0) and (1,1) -> isolated (10).
    const std::vector<vchar64::TerrainCellUpdate> erase_updates = vchar64::ComputeTerrainPaintUpdates(
        map, QSize(4, 4), 256, edge_set, QPoint(2, 1), 0U, true);
    for (const vchar64::TerrainCellUpdate& update : erase_updates) {
        map[static_cast<size_t>(update.coord.y()) * 4U + static_cast<size_t>(update.coord.x())] = update.tileIndex;
    }
    QCOMPARE(map[1U * 4U + 1U], uint16_t { 10U });
    QCOMPARE(map[1U * 4U + 2U], uint16_t { 0U });

    // 3. Entities & Trigger Zones end-to-end: wide-map ASM export emits 16-bit .word for zones too.
    QTemporaryDir entity_temp_dir;
    QVERIFY(entity_temp_dir.isValid());
    vchar64::MapEntityLayer wide_layer;
    wide_layer.entities.push_back(vchar64::MapEntity { 300U, 12U, 1U, { 5U, 9U, 0U, 0U } });
    wide_layer.zones.push_back(vchar64::MapTriggerZone { 280U, 10U, 300U, 18U, 4U, QStringLiteral("BOSS_ROOM") });
    const std::vector<vchar64::EntityType> entity_types = vchar64::MakeDefaultEntityTypes();
    const QString wide_asm_path = entity_temp_dir.filePath(QStringLiteral("wide_entities.asm"));
    const vchar64::Result<qint64> wide_export_result = StateExport::saveEntitiesAsm(
        wide_asm_path,
        wide_layer,
        entity_types,
        QSize(600, 32),
        QSize(40, 25),
        vchar64::EntitySortOrder::kByX,
        QStringLiteral("level_ent"),
        vchar64::AsmDialect::kKickAssembler);
    QVERIFY2(wide_export_result.isOk(), qPrintable(wide_export_result.errorMessage()));
    QFile wide_asm_file(wide_asm_path);
    QVERIFY(wide_asm_file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString wide_asm = QString::fromUtf8(wide_asm_file.readAll());
    QVERIFY(wide_asm.contains(QStringLiteral(".word $012c, $000c")));
    QVERIFY(wide_asm.contains(QStringLiteral(".word $0118, $000a, $012c, $0012")));
    QVERIFY(wide_asm.contains(QStringLiteral(".byte $04\t// BOSS_ROOM")));
}

void TestAnimationsProfilesAndKeymaps::testKmpParserEqualsLiteralAndRejectsNonAsciiQuotedTokens()
{
    // 1. B-19: Documented quoted '=' literal ('='=$3D and '=' = $2B) must parse cleanly.
    {
        const QByteArray kmp_text = "name=EqualsTest\n'='=$3D\n'A'=$41\n";
        vchar64::KeyMapConfig parsed;
        QString error_message;
        QVERIFY2(vchar64::ParseKeyMapText(kmp_text, &parsed, &error_message), qPrintable(error_message));
        QCOMPARE(parsed.customName, QStringLiteral("EqualsTest"));
        QCOMPARE(parsed.customTable[static_cast<size_t>('=')], uint8_t { 0x3DU });
        QCOMPARE(parsed.customTable[static_cast<size_t>('A')], uint8_t { 0x41U });
    }
    {
        const QByteArray kmp_spaced = "'=' = $2B\n";
        vchar64::KeyMapConfig parsed;
        QString error_message;
        QVERIFY2(vchar64::ParseKeyMapText(kmp_spaced, &parsed, &error_message), qPrintable(error_message));
        QCOMPARE(parsed.customTable[static_cast<size_t>('=')], uint8_t { 0x2BU });
    }

    // 2. B-18: Non-Latin-1 Unicode chars ('€'=$42) and NUL/control chars must be rejected
    //    without silently writing into customTable[0].
    {
        const QByteArray euro_kmp = QStringLiteral("'€'=$42\n").toUtf8();
        vchar64::KeyMapConfig parsed;
        const uint8_t before_slot0 = parsed.customTable[0];
        QString error_message;
        QVERIFY(!vchar64::ParseKeyMapText(euro_kmp, &parsed, &error_message));
        QVERIFY(!error_message.isEmpty());
        QCOMPARE(parsed.customTable[0], before_slot0);
    }
    {
        QByteArray nul_kmp;
        nul_kmp.append('\'');
        nul_kmp.append('\0');
        nul_kmp.append("'=$42\n");
        vchar64::KeyMapConfig parsed;
        QString error_message;
        QVERIFY(!vchar64::ParseKeyMapText(nul_kmp, &parsed, &error_message));
    }
    {
        const QByteArray high_latin1_kmp = QStringLiteral("'é'=$42\n").toUtf8();
        vchar64::KeyMapConfig parsed;
        QString error_message;
        QVERIFY(!vchar64::ParseKeyMapText(high_latin1_kmp, &parsed, &error_message));
    }

    // 3. Wave 3: FormatKeyMapText sanitizes CR/LF from customName to prevent .kmp line injection.
    {
        vchar64::KeyMapConfig hostile;
        hostile.preset = vchar64::KeyMapPreset::kUserCustom;
        hostile.customName = QStringLiteral("Evil\n$41=$99\r\nName");
        hostile.customTable = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64UpperScreen);
        const uint8_t expected_a = hostile.customTable[static_cast<size_t>('A')];
        QVERIFY(expected_a != 0x99U);

        const QByteArray formatted = vchar64::FormatKeyMapText(hostile);
        QVERIFY(!formatted.contains("\n$41=$99"));

        vchar64::KeyMapConfig reparsed;
        QString error_message;
        QVERIFY2(vchar64::ParseKeyMapText(formatted, &reparsed, &error_message), qPrintable(error_message));
        QVERIFY(!reparsed.customName.contains(QLatin1Char('\n')));
        QVERIFY(!reparsed.customName.contains(QLatin1Char('\r')));
        QCOMPARE(reparsed.customTable[static_cast<size_t>('A')], expected_a);

        // DeserializeKeyMapChunk rejects name_length > 32, rejects trailing bytes, and sanitizes control chars.
        QByteArray overlong_chunk;
        overlong_chunk.append(static_cast<char>(1)); // version
        overlong_chunk.append(static_cast<char>(static_cast<uint8_t>(vchar64::KeyMapPreset::kC64UpperScreen)));
        overlong_chunk.append(static_cast<char>(33)); // > 32 max name length
        overlong_chunk.append(QByteArray(33, 'A'));
        vchar64::KeyMapConfig decoded;
        QVERIFY(!vchar64::DeserializeKeyMapChunk(overlong_chunk, &decoded));

        QByteArray valid_chunk = vchar64::SerializeKeyMapChunk(hostile);
        QByteArray trailing_chunk = valid_chunk;
        trailing_chunk.append('\x00');
        QVERIFY(!vchar64::DeserializeKeyMapChunk(trailing_chunk, &decoded));

        QByteArray control_name_chunk;
        control_name_chunk.append(static_cast<char>(1));
        control_name_chunk.append(static_cast<char>(static_cast<uint8_t>(vchar64::KeyMapPreset::kC64UpperScreen)));
        control_name_chunk.append(static_cast<char>(6));
        control_name_chunk.append("A\nB\rC ", 6);
        QVERIFY(vchar64::DeserializeKeyMapChunk(control_name_chunk, &decoded));
        QCOMPARE(decoded.customName, QStringLiteral("ABC"));
    }
}

QTEST_GUILESS_MAIN(TestAnimationsProfilesAndKeymaps)
#include "tst_animations_profiles_and_keymaps.moc"
