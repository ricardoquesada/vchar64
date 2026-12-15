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
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "core/animation.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/spritebank.h"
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
    void testHardwareSpritePixelsAndTransforms();
    void testEntityTypeSpriteIndexV1V2Compat();
    void testViceSnapshotRipperModes();
    void testHardwareProfilesAndPalettes();
    void testExpandedKeyMapsAndKmpFormat();
    void testStateUndoRedoAndV6RoundTrip();
    void testCliTier3InfoAndSpriteExports();
    void testSpriteRemovalAndWorkflowRegression();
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

void TestTier3Features::testHardwareSpritePixelsAndTransforms()
{
    vchar64::SpriteBank bank;
    bank.multicolor0 = 2U;
    bank.multicolor1 = 7U;

    vchar64::HardwareSprite base_mc;
    base_mc.name = QStringLiteral("HeroFill");
    base_mc.multicolor = true;
    base_mc.color = 6U;
    base_mc.overlaySpriteIndex = 1;
    base_mc.setPixelPen(0, 0, 1U); // $D025 MC0 (pair 0 -> x=0,1)
    base_mc.setPixelPen(2, 0, 2U); // $D027 Sprite color (pair 1 -> x=2,3)
    base_mc.setPixelPen(4, 0, 3U); // $D026 MC1 (pair 2 -> x=4,5)
    QCOMPARE(base_mc.pixelPen(0, 0), uint8_t { 1U });
    QCOMPARE(base_mc.pixelPen(1, 0), uint8_t { 1U });
    QCOMPARE(base_mc.pixelPen(2, 0), uint8_t { 2U });
    QCOMPARE(base_mc.pixelPen(4, 0), uint8_t { 3U });

    vchar64::HardwareSprite outline_hr;
    outline_hr.name = QStringLiteral("HeroOutline");
    outline_hr.multicolor = false;
    outline_hr.color = 1U;
    outline_hr.setPixelPen(1, 0, 1U);
    QCOMPARE(outline_hr.pixelPen(1, 0), uint8_t { 1U });
    QCOMPARE(outline_hr.pixelPen(0, 0), uint8_t { 0U });

    bank.sprites.push_back(base_mc);
    bank.sprites.push_back(outline_hr);

    // Overlay compositing: pixel (0,0) gets base MC0, pixel (1,0) gets HR outline color (white).
    const QImage rendered = vchar64::RenderSpriteImage(bank, 0, true);
    QCOMPARE(rendered.size(), QSize(24, 21));
    QCOMPARE(rendered.pixelColor(0, 0), Palette::getColor(bank.multicolor0));
    QCOMPARE(rendered.pixelColor(1, 0), Palette::getColor(outline_hr.color));
    QCOMPARE(rendered.pixelColor(2, 0), Palette::getColor(base_mc.color));
    QCOMPARE(rendered.pixelColor(4, 0), Palette::getColor(bank.multicolor1));
    QCOMPARE(rendered.pixelColor(23, 20).alpha(), 0);

    // Horizontal & vertical flip round-trip.
    vchar64::HardwareSprite copy = base_mc;
    copy.flipHorizontally();
    QCOMPARE(copy.pixelPen(22, 0), uint8_t { 1U });
    copy.flipHorizontally();
    QCOMPARE(copy.pixels, base_mc.pixels);
    copy.flipVertically();
    QCOMPARE(copy.pixelPen(0, 20), uint8_t { 1U });
    copy.flipVertically();
    QCOMPARE(copy.pixels, base_mc.pixels);

    // 64-byte alignment + attribute byte.
    const std::vector<uint8_t> packed = vchar64::PackSpritesAligned64(bank);
    QCOMPARE(packed.size(), size_t { 128U });
    QCOMPARE(packed[63], base_mc.attributeByte());
    QCOMPARE(packed[127], outline_hr.attributeByte());

    // Sprite animation sequence.
    vchar64::SpriteAnimation walk;
    walk.name = QStringLiteral("Walk");
    walk.frames = { 0U, 1U };
    walk.durationFrames = 4U;
    walk.pingPong = false;
    QCOMPARE(walk.resolveFrame(0ULL), uint16_t { 0U });
    QCOMPARE(walk.resolveFrame(4ULL), uint16_t { 1U });
    QCOMPARE(walk.resolveFrame(8ULL), uint16_t { 0U });
    bank.animations.push_back(walk);

    // ASM & C formatting.
    const QString asm_out = vchar64::FormatSpritesAsm(bank, QStringLiteral("hero_spr"), vchar64::AsmDialect::kKickAssembler);
    QVERIFY(asm_out.contains(QStringLiteral("hero_spr:")));
    QVERIFY(asm_out.contains(QStringLiteral(".byte")));
    const QString c_out = vchar64::FormatSpritesC(bank, QStringLiteral("hero_spr"));
    QVERIFY(c_out.contains(QStringLiteral("const uint8_t hero_spr[128]")));

    // Binary chunk round-trip.
    const QByteArray sprt_chunk = vchar64::SerializeSpriteBankChunk(bank);
    vchar64::SpriteBank decoded;
    QVERIFY(vchar64::DeserializeSpriteBankChunk(sprt_chunk, &decoded));
    QCOMPARE(decoded, bank);
}

void TestTier3Features::testEntityTypeSpriteIndexV1V2Compat()
{
    std::vector<vchar64::EntityType> types = vchar64::MakeDefaultEntityTypes();
    QVERIFY(!types.empty());
    types[0].spriteIndex = 3;

    std::vector<vchar64::MapEntityLayer> layers(1);
    layers[0].entities.push_back(vchar64::MapEntity { 4U, 5U, types[0].typeId, { 1U, 2U, 0U, 0U } });

    const QByteArray v2_payload = vchar64::SerializeEntityLayerChunk(types, layers);
    QCOMPARE(static_cast<uint8_t>(v2_payload[0]), uint8_t { 2U });

    std::vector<vchar64::EntityType> decoded_types;
    std::vector<vchar64::MapEntityLayer> decoded_layers;
    QVERIFY(vchar64::DeserializeEntityLayerChunk(v2_payload, 1U, &decoded_types, &decoded_layers));
    QCOMPARE(decoded_types.size(), types.size());
    QCOMPARE(decoded_types[0].spriteIndex, int16_t { 3 });
}

void TestTier3Features::testViceSnapshotRipperModes()
{
    std::vector<uint8_t> ram(65536U, 0U);
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x21] = 0U; // Black bg
    vic_regs[0x22] = 2U; // Red mc1
    vic_regs[0x23] = 7U; // Yellow mc2
    vic_regs[0x24] = 6U; // Blue bg3

    // 1. Arbitrary single-byte offsets + custom Color RAM address.
    const uint16_t odd_charset = 0x1235U;
    const uint16_t odd_screen = 0x0503U;
    const uint16_t odd_color = 0x9001U;
    ram[odd_charset + 8U * 3U] = 0xAAU; // Char 3 row 0
    ram[odd_screen + 0U] = 3U; // Cell (0,0) = char 3
    ram[odd_color + 0U] = 0x0EU; // Light blue

    ViceRipConfig odd_cfg;
    odd_cfg.charsetOrBitmapAddress = odd_charset;
    odd_cfg.screenRamAddress = odd_screen;
    odd_cfg.colorRamAddress = static_cast<int32_t>(odd_color);
    odd_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    odd_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);

    State st1;
    const auto r1 = StateImport::ripFromViceSnapshot(st1, ram.data(), color_ram.data(), vic_regs.data(), odd_cfg);
    QVERIFY2(r1.isOk(), qPrintable(r1.errorMessage()));
    QCOMPARE(st1.charset()[8U * 3U], uint8_t { 0xAAU });
    QCOMPARE(st1.getTileIndexFromMap(QPoint(0, 0)), 3);
    QCOMPARE(st1.getColorFromMap(QPoint(0, 0)), 0x0E);

    // 2. Arbitrary 2x2 Tile Table scanner.
    const uint16_t tile_tbl = 0x3123U;
    ram[tile_tbl + 4U] = 10U;
    ram[tile_tbl + 5U] = 11U;
    ram[tile_tbl + 6U] = 12U;
    ram[tile_tbl + 7U] = 13U;
    ram[odd_screen + 1U] = 1U; // Tile #1 at cell (1,0)

    ViceRipConfig tile_cfg;
    tile_cfg.charsetOrBitmapAddress = odd_charset;
    tile_cfg.screenRamAddress = odd_screen;
    tile_cfg.useTileTable = true;
    tile_cfg.tileTableAddress = tile_tbl;
    tile_cfg.tileSize = QSize(2, 2);
    tile_cfg.tileCount = 16;
    tile_cfg.mapSize = QSize(20, 12);

    State st2;
    const auto r2 = StateImport::ripFromViceSnapshot(st2, ram.data(), color_ram.data(), vic_regs.data(), tile_cfg);
    QVERIFY2(r2.isOk(), qPrintable(r2.errorMessage()));
    QVERIFY(st2.isArbitraryTileLayout());
    QCOMPARE(st2.tileProperties().size, QSize(2, 2));
    QCOMPARE(st2.getTileCharIndex(1, 0, 0), 10);
    QCOMPARE(st2.getTileCharIndex(1, 1, 1), 13);
    QCOMPARE(st2.getTileIndexFromMap(QPoint(1, 0)), 1);

    // 3. Picture Rip Mode (40x25 Bitmap Multicolor).
    const uint16_t bmp_addr = 0x6000U;
    const uint16_t scr_addr = 0x4000U;
    ram[bmp_addr + 0U] = 0x5AU;
    ram[scr_addr + 0U] = 0x3AU; // VmxHi=3, VmxLo=10
    color_ram[0] = 0x05U; // Green

    ViceRipConfig pic_cfg;
    pic_cfg.charsetOrBitmapAddress = bmp_addr;
    pic_cfg.screenRamAddress = scr_addr;
    pic_cfg.colorRamAddress = -1; // Hardware $D800
    pic_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    pic_cfg.pictureRipMode = true;

    State st3;
    const auto r3 = StateImport::ripFromViceSnapshot(st3, ram.data(), color_ram.data(), vic_regs.data(), pic_cfg);
    QVERIFY2(r3.isOk(), qPrintable(r3.errorMessage()));
    QCOMPARE(st3.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(st3.activeCharCount(), 1000);
    QCOMPARE(st3.charset()[0], uint8_t { 0x5AU });
    QCOMPARE(st3.getScreenColorFromMap(QPoint(0, 0)), 0x3A);
    QCOMPARE(st3.getColorFromMap(QPoint(0, 0)), 0x05);

    // 4. Active VIC-II Sprite Ripping ($D015, $D01C, $D025-$D02E, Screen+$03F8..$03FF,
    //    Hi-Res overlay auto-pairing on matching X/Y, and optional Map Entity placement).
    vic_regs[0x15] = 0x07U; // Enable sprites 0, 1, 2
    vic_regs[0x1C] = 0x01U; // Sprite 0 = Multicolor; sprites 1 & 2 = Hi-Res
    vic_regs[0x25] = 0x0AU; // MC0 = light red
    vic_regs[0x26] = 0x09U; // MC1 = brown
    vic_regs[0x27] = 0x05U; // Sprite 0 = green
    vic_regs[0x28] = 0x01U; // Sprite 1 = white (overlay for sprite 0)
    vic_regs[0x29] = 0x07U; // Sprite 2 = yellow
    // Sprite 0 & Sprite 1 share (X=104, Y=114) -> overlay pair! Sprite 2 at (X=280, Y=90) (X MSB bit 2 set).
    vic_regs[0x00] = 104U;
    vic_regs[0x01] = 114U;
    vic_regs[0x02] = 104U;
    vic_regs[0x03] = 114U;
    vic_regs[0x04] = 24U; // 256 + 24 = 280
    vic_regs[0x05] = 90U;
    vic_regs[0x10] = 0x04U; // X MSB bit 2 for sprite 2
    // VIC bank 1 ($4000..$7FFF, from scr_addr = $4000): pointers at $43F8..$43FA -> $4000 + ptr*64.
    ram[scr_addr + 0x03F8U] = 0x80U; // $6000
    ram[scr_addr + 0x03F9U] = 0x81U; // $6040
    ram[scr_addr + 0x03FAU] = 0x82U; // $6080
    ram[0x6000U + 0U] = 0xF0U;
    ram[0x6040U + 1U] = 0x3CU;
    ram[0x6080U + 2U] = 0x81U;

    ViceRipConfig active_spr_cfg = pic_cfg;
    active_spr_cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
    active_spr_cfg.placeActiveSpritesAsEntities = true;

    State st4;
    const auto r4 = StateImport::ripFromViceSnapshot(st4, ram.data(), color_ram.data(), vic_regs.data(), active_spr_cfg);
    QVERIFY2(r4.isOk(), qPrintable(r4.errorMessage()));
    QCOMPARE(st4.spriteBank().multicolor0, uint8_t { 0x0AU });
    QCOMPARE(st4.spriteBank().multicolor1, uint8_t { 0x09U });
    QCOMPARE(st4.spriteBank().sprites.size(), size_t { 3U });
    QVERIFY(st4.spriteBank().sprites[0].multicolor);
    QVERIFY(!st4.spriteBank().sprites[1].multicolor);
    QCOMPARE(st4.spriteBank().sprites[0].color, uint8_t { 0x05U });
    QCOMPARE(st4.spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
    QCOMPARE(st4.spriteBank().sprites[0].pixels[0], uint8_t { 0xF0U });
    QCOMPARE(st4.spriteBank().sprites[1].pixels[1], uint8_t { 0x3CU });
    QCOMPARE(st4.spriteBank().sprites[2].pixels[2], uint8_t { 0x81U });
    // Overlay partner sprite 1 is skipped as a duplicate entity -> 2 placed entities (sprite 0 + sprite 2).
    QCOMPARE(st4.entityTypes().size(), size_t { 2U });
    QCOMPARE(st4.entityLayer().entities.size(), size_t { 2U });
    QCOMPARE(st4.entityTypes()[0].spriteIndex, int16_t { 0 });
    QCOMPARE(st4.entityTypes()[1].spriteIndex, int16_t { 2 });
    QCOMPARE(st4.entityLayer().entities[0].x, uint16_t { 11U }); // (104 - 24 + 12) / 8 = 11
    QCOMPARE(st4.entityLayer().entities[0].y, uint16_t { 9U }); // (114 - 50 + 10) / 8 = 9
    QCOMPARE(st4.entityLayer().entities[1].x, uint16_t { 33U }); // (280 - 24 + 12) / 8 = 33
    QCOMPARE(st4.entityLayer().entities[1].y, uint16_t { 6U }); // (90 - 50 + 10) / 8 = 6

    // 5. Contiguous RAM Bank Sprite Ripping ($6000, 4 sprites, Multicolor).
    ViceRipConfig bank_spr_cfg = odd_cfg;
    bank_spr_cfg.spriteMode = ViceSpriteRipMode::kRamBank;
    bank_spr_cfg.spriteBankAddress = 0x6000U;
    bank_spr_cfg.spriteCount = 4;
    bank_spr_cfg.spriteBankMulticolor = true;

    State st5;
    const auto r5 = StateImport::ripFromViceSnapshot(st5, ram.data(), color_ram.data(), vic_regs.data(), bank_spr_cfg);
    QVERIFY2(r5.isOk(), qPrintable(r5.errorMessage()));
    QCOMPARE(st5.spriteBank().sprites.size(), size_t { 4U });
    QVERIFY(st5.spriteBank().sprites[0].multicolor);
    QCOMPARE(st5.spriteBank().sprites[0].pixels[0], uint8_t { 0xF0U });
    QCOMPARE(st5.spriteBank().sprites[1].pixels[1], uint8_t { 0x3CU });
    QCOMPARE(st5.spriteBank().sprites[2].pixels[2], uint8_t { 0x81U });
    QVERIFY(st5.entityLayer().entities.empty());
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

    vchar64::SpriteBank bank;
    bank.multicolor0 = 4U;
    bank.multicolor1 = 9U;
    vchar64::HardwareSprite sp;
    sp.name = QStringLiteral("Ship");
    sp.color = 14U;
    sp.setPixelPen(12, 10, 1U);
    bank.sprites.push_back(sp);
    state.setSpriteBank(bank);
    QCOMPARE(state.spriteBank(), bank);
    state.undo();
    QVERIFY(!state.hasSprites());
    state.redo();
    QCOMPARE(state.spriteBank(), bank);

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
    QCOMPARE(reloaded.spriteBank(), bank);
    QCOMPARE(reloaded.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
    QCOMPARE(reloaded.keyMapConfig(), km);

    // 4. JSON export includes Tier 3 sections.
    const QString json_path = tmp.filePath(QStringLiteral("tier3.json"));
    const auto json_res = StateExport::saveJson(state, json_path);
    QVERIFY2(json_res.isOk(), qPrintable(json_res.errorMessage()));
    QFile jf(json_path);
    QVERIFY(jf.open(QIODevice::ReadOnly));
    const QJsonObject jroot = QJsonDocument::fromJson(jf.readAll()).object();
    QCOMPARE(jroot.value(QStringLiteral("hardwareProfile")).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("atari"));
    QCOMPARE(jroot.value(QStringLiteral("animations")).toObject().value(QStringLiteral("tileAnimations")).toArray().size(), 1);
    QCOMPARE(jroot.value(QStringLiteral("sprites")).toObject().value(QStringLiteral("sprites")).toArray().size(), 1);
}

void TestTier3Features::testCliTier3InfoAndSpriteExports()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    State state;
    state.setHardwarePlatform(vchar64::HardwarePlatform::kC128Vdc);
    vchar64::SpriteBank bank;
    vchar64::HardwareSprite sp;
    sp.name = QStringLiteral("Laser");
    sp.color = 7U;
    sp.setPixelPen(0, 0, 1U);
    bank.sprites.push_back(sp);
    state.setSpriteBank(bank);

    const QString proj_path = tmp.filePath(QStringLiteral("cli_tier3.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, proj_path).isOk());

    // 1. vchar64-cli info --json
    QProcess info_proc;
    info_proc.start(QStringLiteral(VCHAR64_CLI_PATH), { QStringLiteral("info"), proj_path, QStringLiteral("--json") });
    QVERIFY(info_proc.waitForFinished(10000));
    QCOMPARE(info_proc.exitCode(), 0);
    const QJsonObject info_obj = QJsonDocument::fromJson(info_proc.readAllStandardOutput()).object();
    QCOMPARE(info_obj.value(QStringLiteral("hardwareProfile")).toString(), QStringLiteral("vdc"));
    QCOMPARE(info_obj.value(QStringLiteral("sprites")).toInt(), 1);

    // 2. sprites-prg with custom --addr 0x2400 (2-byte LE header + 64-byte sprite = 66 bytes).
    const QString prg_path = tmp.filePath(QStringLiteral("laser.prg"));
    QProcess prg_proc;
    prg_proc.start(
        QStringLiteral(VCHAR64_CLI_PATH),
        { QStringLiteral("export"), proj_path, QStringLiteral("--format"), QStringLiteral("sprites-prg"), QStringLiteral("--addr"), QStringLiteral("0x2400"), QStringLiteral("--out"), prg_path });
    QVERIFY(prg_proc.waitForFinished(10000));
    QCOMPARE(prg_proc.exitCode(), 0);
    QFile pf(prg_path);
    QVERIFY(pf.open(QIODevice::ReadOnly));
    const QByteArray prg_bytes = pf.readAll();
    QCOMPARE(prg_bytes.size(), qsizetype { 66 });
    QCOMPARE(static_cast<uint8_t>(prg_bytes[0]), uint8_t { 0x00U });
    QCOMPARE(static_cast<uint8_t>(prg_bytes[1]), uint8_t { 0x24U });

    // 3. sprites-asm and sprites-c
    const QString asm_path = tmp.filePath(QStringLiteral("laser.asm"));
    QProcess asm_proc;
    asm_proc.start(
        QStringLiteral(VCHAR64_CLI_PATH),
        { QStringLiteral("export"), proj_path, QStringLiteral("--format"), QStringLiteral("sprites-asm"), QStringLiteral("--dialect"), QStringLiteral("ca65"), QStringLiteral("--out"), asm_path });
    QVERIFY(asm_proc.waitForFinished(10000));
    QCOMPARE(asm_proc.exitCode(), 0);
    QVERIFY(QFileInfo::exists(asm_path));

    const QString c_path = tmp.filePath(QStringLiteral("laser.c"));
    QProcess c_proc;
    c_proc.start(
        QStringLiteral(VCHAR64_CLI_PATH),
        { QStringLiteral("export"), proj_path, QStringLiteral("--format"), QStringLiteral("sprites-c"), QStringLiteral("--out"), c_path });
    QVERIFY(c_proc.waitForFinished(10000));
    QCOMPARE(c_proc.exitCode(), 0);
    QVERIFY(QFileInfo::exists(c_path));
}

void TestTier3Features::testSpriteRemovalAndWorkflowRegression()
{
    // 1. SpriteBank::removeSpriteAt updates both overlaySpriteIndex and SpriteAnimation::frames.
    vchar64::SpriteBank bank;
    for (int i = 0; i < 4; ++i) {
        vchar64::HardwareSprite sp;
        sp.name = QStringLiteral("S%1").arg(i);
        bank.sprites.push_back(sp);
    }
    bank.sprites[0].overlaySpriteIndex = 1; // points to sprite being deleted -> cleared to -1
    bank.sprites[2].overlaySpriteIndex = 3; // points past deleted sprite -> decremented to 2
    bank.animations.push_back(vchar64::SpriteAnimation { QStringLiteral("Cycle"), { 0U, 1U, 2U, 3U }, 4U, false });

    QVERIFY(!bank.removeSpriteAt(99U));
    QVERIFY(bank.removeSpriteAt(1U));
    QCOMPARE(bank.sprites.size(), size_t { 3U });
    QCOMPARE(bank.sprites[0].overlaySpriteIndex, int16_t { -1 });
    QCOMPARE(bank.sprites[1].overlaySpriteIndex, int16_t { 2 });
    QCOMPARE(bank.animations[0].frames, (std::vector<uint16_t> { 0U, 1U, 2U }));

    // 2. Materials end-to-end: default palette names + per-char material assignment + ASM export.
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
