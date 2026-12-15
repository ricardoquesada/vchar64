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

// Offscreen Qt6::Widgets end-to-end GUI verification for Materials, Terrains,
// Hardware Sprites, Entities, Animations, Key Maps, Hardware Profiles, and the
// upgraded VICE Snapshot dialog. Also captures deterministic documentation
// screenshots when `VCHAR64_CAPTURE_SCREENSHOTS_DIR` is set in the environment.

#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "animationeditordialog.h"
#include "core/animation.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/spritebank.h"
#include "core/terrainset.h"
#include "entityeditordialog.h"
#include "fontkerningdialog.h"
#include "hardwareprofiledialog.h"
#include "importfontdialog.h"
#include "importvicedialog.h"
#include "keymapeditordialog.h"
#include "mainwindow.h"
#include "mapwidget.h"
#include "materialpalettedialog.h"
#include "palette.h"
#include "preferences.h"
#include "spriteeditordialog.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "terraineditordialog.h"
#include "ui/activedocumentrelay.h"

namespace {

void ApplyDarkFusionTheme()
{
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
#endif
    QPalette dark;
    dark.setColor(QPalette::All, QPalette::Window, QColor(42, 43, 47));
    dark.setColor(QPalette::All, QPalette::WindowText, QColor(232, 234, 238));
    dark.setColor(QPalette::All, QPalette::Base, QColor(28, 29, 32));
    dark.setColor(QPalette::All, QPalette::AlternateBase, QColor(36, 37, 41));
    dark.setColor(QPalette::All, QPalette::ToolTipBase, QColor(42, 43, 47));
    dark.setColor(QPalette::All, QPalette::ToolTipText, QColor(232, 234, 238));
    dark.setColor(QPalette::All, QPalette::Text, QColor(232, 234, 238));
    dark.setColor(QPalette::All, QPalette::Button, QColor(54, 56, 62));
    dark.setColor(QPalette::All, QPalette::ButtonText, QColor(232, 234, 238));
    dark.setColor(QPalette::All, QPalette::BrightText, Qt::white);
    dark.setColor(QPalette::All, QPalette::Highlight, QColor(74, 136, 214));
    dark.setColor(QPalette::All, QPalette::HighlightedText, Qt::white);
    dark.setColor(QPalette::Disabled, QPalette::Text, QColor(125, 128, 136));
    dark.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(125, 128, 136));
    dark.setColor(QPalette::Disabled, QPalette::WindowText, QColor(125, 128, 136));
    QApplication::setPalette(dark);
    qApp->setStyleSheet(QStringLiteral(
        "QMainWindow, QDockWidget, QDockWidget > QWidget, QDockWidget::title, QToolBar, QStatusBar, QStackedWidget, QStackedWidget > QWidget, QTabBar { background-color: #2a2b2f; color: #e8eaee; }"));
}

void PaintSpriteRowsMc(
    vchar64::HardwareSprite& sp,
    const std::array<const char*, 21>& rows)
{
    sp.multicolor = true;
    sp.clear();
    for (int y = 0; y < 21; ++y) {
        const char* line = rows[static_cast<size_t>(y)];
        for (int mx = 0; mx < 12 && line[mx] != '\0'; ++mx) {
            uint8_t pen = 0U;
            if (line[mx] == '1') {
                pen = 1U;
            } else if (line[mx] == '2') {
                pen = 2U;
            } else if (line[mx] == '3') {
                pen = 3U;
            }
            sp.setPixelPen(mx * 2, y, pen);
        }
    }
}

void PaintSpriteRowsHr(
    vchar64::HardwareSprite& sp,
    const std::array<const char*, 21>& rows)
{
    sp.multicolor = false;
    sp.clear();
    for (int y = 0; y < 21; ++y) {
        const char* line = rows[static_cast<size_t>(y)];
        for (int x = 0; x < 24 && line[x] != '\0'; ++x) {
            sp.setPixelPen(x, y, (line[x] != '.') ? 1U : 0U);
        }
    }
}

[[nodiscard]] vchar64::SpriteBank BuildDemoSpriteBank()
{
    vchar64::SpriteBank bank;
    bank.multicolor0 = 10U; // Light red (skin / highlight)
    bank.multicolor1 = 9U; // Brown (helmet / boots / shadow)

    // Sprite 0: Multicolor C64 Commando Hero (linked to Sprite 1 white Hi-Res highlight/outline)
    vchar64::HardwareSprite hero_mc;
    hero_mc.name = QStringLiteral("Hero Fill");
    hero_mc.color = 5U; // Green uniform
    hero_mc.overlaySpriteIndex = 1;
    PaintSpriteRowsMc(hero_mc, { {
                                   "....3333....",
                                   "...333333...",
                                   "...311113...",
                                   "...111111...",
                                   "....1111....",
                                   "...222222...",
                                   "..22222222..",
                                   "..22322322..",
                                   "..12222221..",
                                   "..12233221..",
                                   "...222222...",
                                   "...222222...",
                                   "...333333...",
                                   "...22..22...",
                                   "...22..22...",
                                   "...22..22...",
                                   "...22..22...",
                                   "...33..33...",
                                   "..333..333..",
                                   "..333..333..",
                                   "............",
                               } });

    // Sprite 1: Hi-Res White visor/badge/gun highlight overlay for Hero
    vchar64::HardwareSprite hero_hr;
    hero_hr.name = QStringLiteral("Hero Outline");
    hero_hr.color = 1U; // White crisp hi-res details
    PaintSpriteRowsHr(hero_hr, { {
                                   "........########........",
                                   "......##........##......",
                                   "......#..........#......",
                                   "........##....##........",
                                   "........................",
                                   "......#..........#......",
                                   "....##............##....",
                                   "..........####..........",
                                   "....#..............#....",
                                   "..................######",
                                   "......#..........#......",
                                   "......#..........#......",
                                   "......############......",
                                   "......#....##....#......",
                                   "......#....##....#......",
                                   "......#....##....#......",
                                   "......#....##....#......",
                                   "......#....##....#......",
                                   "....###....##....###....",
                                   "....################....",
                                   "........................",
                               } });

    // Sprite 2: Multicolor Enemy Guard
    vchar64::HardwareSprite enemy_mc;
    enemy_mc.name = QStringLiteral("Enemy Guard");
    enemy_mc.color = 2U; // Red armor
    PaintSpriteRowsMc(enemy_mc, { {
                                    "...222222...",
                                    "..22222222..",
                                    "..21122112..",
                                    "..22222222..",
                                    "....3333....",
                                    "..22222222..",
                                    ".2221221222.",
                                    ".2222222222.",
                                    ".3222332223.",
                                    ".3.222222.3.",
                                    "...222222...",
                                    "...333333...",
                                    "...22..22...",
                                    "...22..22...",
                                    "...22..22...",
                                    "...33..33...",
                                    "..333..333..",
                                    "..333..333..",
                                    "............",
                                    "............",
                                    "............",
                                } });

    // Sprite 3: Hi-Res Golden Star collectible
    vchar64::HardwareSprite star_hr;
    star_hr.name = QStringLiteral("Power Star");
    star_hr.color = 7U; // Yellow
    PaintSpriteRowsHr(star_hr, { {
                                   "........................",
                                   "...........##...........",
                                   "...........##...........",
                                   "..........####..........",
                                   "..........####..........",
                                   ".........######.........",
                                   ".........######.........",
                                   "..####################..",
                                   "...##################...",
                                   "....################....",
                                   ".....##############.....",
                                   "......############......",
                                   ".......##########.......",
                                   "......############......",
                                   "......#####..#####......",
                                   ".....#####....#####.....",
                                   ".....####......####.....",
                                   "....####........####....",
                                   "....###..........###....",
                                   "........................",
                                   "........................",
                               } });

    bank.sprites = { hero_mc, hero_hr, enemy_mc, star_hr };
    bank.animations.push_back(vchar64::SpriteAnimation {
        QStringLiteral("Hero Idle"),
        { 0U, 2U, 3U },
        10U,
        true,
    });
    return bank;
}

// Writes a minimal valid C64 VICE .vsf snapshot populated with the default C64
// uppercase charset, demo screen banner, and 4 active hardware sprites for ImportVICEDialog tests.
[[nodiscard]] bool WriteDemoViceSnapshot(const QString& path)
{
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        return false;
    }

    StateImport::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", 19);
    hdr.major = 1U;
    hdr.minor = 1U;
    std::memcpy(hdr.machine, "C64", 3);
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    auto write_module = [&](const char* name, const void* payload, size_t payload_size) {
        StateImport::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1);
        mod.major = 1U;
        mod.minor = 1U;
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_size));
        out.write(reinterpret_cast<const char*>(&mod), sizeof(mod));
        out.write(reinterpret_cast<const char*>(payload), static_cast<qint64>(payload_size));
    };

    auto c64mem = std::make_unique<StateImport::VICESnapshotC64Mem>();
    std::memset(c64mem.get(), 0, sizeof(*c64mem));
    // Copy built-in C64 uppercase charset at $2000.
    QFile chargen(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    if (chargen.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = chargen.read(2048);
        std::memcpy(c64mem->ram + 0x2000, bytes.constData(), static_cast<size_t>(bytes.size()));
    }
    // Fill Screen RAM at $0400 with a decorative C64 border and title text.
    std::memset(c64mem->ram + 0x0400, 0x20, 1000);
    for (int x = 0; x < 40; ++x) {
        c64mem->ram[0x0400 + x] = 0x43U;
        c64mem->ram[0x0400 + 24 * 40 + x] = 0x43U;
    }
    const char* banner1 = "   **** VCHAR64 VICE SNAPSHOT ****   ";
    const char* banner2 = "  CHARSET, MAP, TILE & SPRITE RIPPER ";
    for (int i = 0; banner1[i] != '\0'; ++i) {
        const uint8_t ch = static_cast<uint8_t>(banner1[i]);
        c64mem->ram[0x0400 + 8 * 40 + 1 + i] = (ch >= 'A' && ch <= 'Z') ? static_cast<uint8_t>(ch - 64U) : ch;
    }
    for (int i = 0; banner2[i] != '\0'; ++i) {
        const uint8_t ch = static_cast<uint8_t>(banner2[i]);
        c64mem->ram[0x0400 + 11 * 40 + 1 + i] = (ch >= 'A' && ch <= 'Z') ? static_cast<uint8_t>(ch - 64U) : ch;
    }

    // Place 4 authentic 64-byte hardware sprites at $3000..$30FF and point $07F8..$07FB to them.
    const vchar64::SpriteBank demo_sprites = BuildDemoSpriteBank();
    for (size_t s = 0U; s < demo_sprites.sprites.size(); ++s) {
        const std::array<uint8_t, 64> blk = demo_sprites.sprites[s].toAlignedBlock();
        std::memcpy(c64mem->ram + 0x3000 + s * 64U, blk.data(), blk.size());
        c64mem->ram[0x07F8 + s] = static_cast<uint8_t>(0xC0U + s); // $3000 / 64 = $C0
    }
    write_module("C64MEM", c64mem.get(), sizeof(*c64mem));

    StateImport::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U; // VIC bank 0 ($0000..$3FFF)
    write_module("CIA2", &cia2, sizeof(cia2));

    auto vic = std::make_unique<StateImport::VICESnapshotVICII>();
    std::memset(vic.get(), 0, sizeof(*vic));
    vic->registers[0x15] = 0x0FU; // Enable sprites 0..3
    vic->registers[0x18] = 0x18U; // Screen = $0400, Charset = $2000
    vic->registers[0x1C] = 0x05U; // Sprites 0 & 2 Multicolor, 1 & 3 Hi-Res
    vic->registers[0x21] = 6U; // Blue background
    vic->registers[0x22] = 14U;
    vic->registers[0x23] = 1U;
    vic->registers[0x25] = demo_sprites.multicolor0;
    vic->registers[0x26] = demo_sprites.multicolor1;
    // Place Hero Fill (0) & Hero Outline (1) at identical (X=120, Y=130) for automatic overlay pairing!
    vic->registers[0x00] = 120U;
    vic->registers[0x01] = 130U;
    vic->registers[0x02] = 120U;
    vic->registers[0x03] = 130U;
    vic->registers[0x04] = 200U;
    vic->registers[0x05] = 130U;
    vic->registers[0x06] = 160U;
    vic->registers[0x07] = 165U;
    for (size_t s = 0U; s < demo_sprites.sprites.size(); ++s) {
        vic->registers[0x27 + s] = demo_sprites.sprites[s].color;
    }
    for (size_t i = 0U; i < 1024U; ++i) {
        vic->color_ram[i] = ((i / 40U) == 8U) ? 1U : (((i / 40U) == 11U) ? 7U : 14U);
    }
    write_module("VIC-II", vic.get(), sizeof(*vic));
    return true;
}

// Builds a clean 1x1-tile C64 dungeon wall tileset where tiles 1..16 depict
// every 4-bit NESW connection pattern (N=1, E=2, S=4, W=8) for autotiling!
[[nodiscard]] std::unique_ptr<State> BuildDungeonTerrainDemoState()
{
    auto st = std::make_unique<State>();
    st->setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    st->setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black floor
    st->setPenColorDirect(State::PEN_FOREGROUND, 14U); // Light blue/stone wall
    st->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    State::CharsetBuffer cs(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);

    // Tile 0: subtle dotted stone floor
    cs[0] = 0x00U;
    cs[2] = 0x20U;
    cs[6] = 0x04U;

    // Tiles 1..16 correspond to NESW bitmasks 0..15.
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        const size_t tile_idx = static_cast<size_t>(mask + 1U);
        std::array<uint8_t, 8> g { };
        // Core stone pillar in pixels [2..5, 2..5]
        for (int y = 2; y <= 5; ++y) {
            g[static_cast<size_t>(y)] |= 0x3CU;
        }
        if ((mask & 0x01U) != 0U) { // N
            g[0] |= 0x3CU;
            g[1] |= 0x3CU;
        }
        if ((mask & 0x02U) != 0U) { // E
            for (int y = 2; y <= 5; ++y) {
                g[static_cast<size_t>(y)] |= 0x03U;
            }
        }
        if ((mask & 0x04U) != 0U) { // S
            g[6] |= 0x3CU;
            g[7] |= 0x3CU;
        }
        if ((mask & 0x08U) != 0U) { // W
            for (int y = 2; y <= 5; ++y) {
                g[static_cast<size_t>(y)] |= 0xC0U;
            }
        }
        // Carve subtle brick mortar dot inside core so walls read as masonry
        g[3] = static_cast<uint8_t>(g[3] & ~0x10U);
        g[4] = static_cast<uint8_t>(g[4] & ~0x08U);

        std::copy_n(g.data(), 8U, cs.data() + tile_idx * 8U);
    }

    State::TileColorsBuffer colors(State::kLegacyTileColorsCount, 15U); // Light grey stone
    colors[0] = 11U; // Dark grey floor
    State::MapBuffer map(40U * 25U, 0U);
    State::ColorMapBuffer cmap(40U * 25U, 15U);

    static_cast<void>(st->assignImportedBuffers(
        cs,
        colors,
        QSize(40, 25),
        std::vector<State::MapBuffer> { std::move(map) },
        std::vector<State::ColorMapBuffer> { std::move(cmap) },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_HIRES));
    st->setPenColorDirect(State::PEN_BACKGROUND, 0U);
    st->setPenColorDirect(State::PEN_FOREGROUND, 15U);
    st->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    vchar64::TerrainSet wall_set;
    wall_set.name = QStringLiteral("Dungeon Walls");
    wall_set.matchType = vchar64::TerrainMatchType::kEdge4;
    wall_set.emptyTile = 0U;
    wall_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Stone Wall"), QColor(72, 199, 116) });
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tm;
        tm.baseTerrain = 1U;
        tm.sides[0] = ((mask & 0x01U) != 0U) ? 1U : 0U;
        tm.sides[1] = ((mask & 0x02U) != 0U) ? 1U : 0U;
        tm.sides[2] = ((mask & 0x04U) != 0U) ? 1U : 0U;
        tm.sides[3] = ((mask & 0x08U) != 0U) ? 1U : 0U;
        wall_set.tileMasks[static_cast<uint16_t>(mask + 1U)] = tm;
    }
    st->setTerrainSetsDirect({ wall_set });
    return st;
}

void SaveScreenshotIfRequested(QWidget* widget, const QString& filename)
{
    const QByteArray dir_env = qgetenv("VCHAR64_CAPTURE_SCREENSHOTS_DIR");
    if (dir_env.isEmpty() || widget == nullptr) {
        return;
    }
    const QDir out_dir(QString::fromUtf8(dir_env));
    out_dir.mkpath(QStringLiteral("."));
    QApplication::processEvents();
    const QPixmap shot = widget->grab();
    const QString out_path = out_dir.filePath(filename);
    const bool ok = shot.save(out_path, "PNG");
    QVERIFY2(ok, qPrintable(QStringLiteral("Failed to save screenshot: %1").arg(out_path)));
}

void SaveDemoExampleIfRequested(const State& state, const QString& filename)
{
    const QByteArray dir_env = qgetenv("VCHAR64_EXPORT_DEMO_EXAMPLES_DIR");
    if (dir_env.isEmpty()) {
        return;
    }
    const QDir out_dir(QString::fromUtf8(dir_env));
    out_dir.mkpath(QStringLiteral("."));
    const QString out_path = out_dir.filePath(filename);
    const auto res = StateExport::saveVChar64(state, out_path);
    QVERIFY2(res.isOk(), qPrintable(QStringLiteral("Failed to save demo example '%1': %2").arg(out_path, res.errorMessage())));
}

} // namespace

class TestGuiWorkflows : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testMaterialsEndToEnd();
    void testTerrainsEndToEndAndRefreshSync();
    void testSpritesAndEntitiesEndToEnd();
    void testAnimationsKeyMapsProfilesAndViceDialog();
    void testBundledDemoExamplesLoadCleanly();
    void testCaptureDocumentationScreenshots();
};

void TestGuiWorkflows::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VChar64TestOrg"));
    QCoreApplication::setApplicationName(QStringLiteral("VChar64GuiWorkflowTests"));
    ApplyDarkFusionTheme();
}

void TestGuiWorkflows::cleanupTestCase()
{
    MainWindow::deleteInstance();
    Preferences::deleteInstance();
}

void TestGuiWorkflows::testMaterialsEndToEnd()
{
    MainWindow* const win = MainWindow::getInstance();
    win->resize(1280, 800);
    win->show();
    QApplication::processEvents();

    auto doc = std::make_unique<State>();
    State* const st = doc.get();
    win->adoptDocument(std::move(doc));
    QApplication::processEvents();

    // Open MaterialPaletteDialog, verify default presets are loaded, edit slot 6 -> "Ice".
    MaterialPaletteDialog dlg(st->materialPalette(), win);
    dlg.show();
    QApplication::processEvents();
    vchar64::MaterialPalette custom = dlg.resultPalette();
    QCOMPARE(custom.nameForId(1), QStringLiteral("Solid"));
    custom.entries[6].name = QStringLiteral("Ice");
    custom.entries[6].color = QColor(120, 225, 255, 255);
    st->setMaterialPalette(custom);
    QCOMPARE(st->materialPalette().nameForId(6), QStringLiteral("Ice"));

    // Assign material 1 (Solid) to char 0 and verify MapWidget Material Vision toggles cleanly.
    st->setCharMaterial(0, 1U);
    QCOMPARE(st->getCharMaterial(0), uint8_t { 1U });

    MapWidget* const map_widget = win->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->enableMaterialVision(true);
    QVERIFY(map_widget->isMaterialVisionEnabled());
    map_widget->repaint();
    map_widget->enableMaterialVision(false);
}

void TestGuiWorkflows::testTerrainsEndToEndAndRefreshSync()
{
    MainWindow* const win = MainWindow::getInstance();

    // Save a project containing a Terrain Set to disk, then open it via MainWindow::openFile()
    // to verify the refresh() fix populates the Terrain toolbar combobox immediately!
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString proj_path = tmp.filePath(QStringLiteral("dungeon_terrains.vchar64proj"));
    {
        std::unique_ptr<State> dungeon = BuildDungeonTerrainDemoState();
        QVERIFY(StateExport::saveVChar64(*dungeon, proj_path).isOk());
    }

    QVERIFY(win->openFile(proj_path));
    QApplication::processEvents();

    // Verify Map toolbar Terrain combobox is enabled and shows "Dungeon Walls: Stone Wall".
    QComboBox* terrain_combo = nullptr;
    for (QComboBox* cb : win->findChildren<QComboBox*>()) {
        if (cb->toolTip().contains(QStringLiteral("Terrain Brush"))) {
            terrain_combo = cb;
            break;
        }
    }
    QVERIFY(terrain_combo != nullptr);
    QVERIFY(terrain_combo->isEnabled());
    QCOMPARE(terrain_combo->currentText(), QStringLiteral("Dungeon Walls: Stone Wall"));

    // Verify TerrainEditorDialog displays coverage = 16 / 16 and lets user click tiles.
    MapWidget* const map_widget = win->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    std::unique_ptr<State> dungeon = BuildDungeonTerrainDemoState();
    TerrainEditorDialog tdlg(*dungeon, win);
    tdlg.show();
    QApplication::processEvents();
    QCOMPARE(tdlg.resultTerrainSets().size(), size_t { 1U });
    QCOMPARE(tdlg.resultTerrainSets()[0].coveredPatternCount(1U), 16);
}

void TestGuiWorkflows::testSpritesAndEntitiesEndToEnd()
{
    MainWindow* const win = MainWindow::getInstance();
    auto doc = std::make_unique<State>();
    State* const st = doc.get();
    st->setSpriteBank(BuildDemoSpriteBank());

    std::vector<vchar64::EntityType> types = vchar64::MakeDefaultEntityTypes();
    types[0].spriteIndex = 0; // PlayerSpawn -> Hero Fill (+ Hero Outline overlay)
    types[1].spriteIndex = 2; // Enemy -> Enemy Guard
    types[2].spriteIndex = 3; // Item -> Power Star
    st->setEntityTypes(types);

    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 5U, 5U, types[0].typeId, { 0U, 0U, 0U, 0U } });
    layer.entities.push_back(vchar64::MapEntity { 10U, 6U, types[1].typeId, { 1U, 0U, 0U, 0U } });
    layer.zones.push_back(vchar64::MapTriggerZone { 3U, 3U, 10U, 6U, 1U, QStringLiteral("SpawnArea") });
    st->setMapEntityLayer(0, layer);

    win->adoptDocument(std::move(doc));
    QApplication::processEvents();

    SpriteEditorDialog sdlg(st, win);
    sdlg.show();
    QApplication::processEvents();
    QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 4U });
    QCOMPARE(sdlg.spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });

    EntityEditorDialog edlg(st, win);
    edlg.show();
    QApplication::processEvents();
    QCOMPARE(edlg.entityTypes()[0].spriteIndex, int16_t { 0 });

    // Switch to Tab 2 ("Placed Entities") and verify human-readable type name + named parameter labels.
    QTabWidget* const tabs = edlg.findChild<QTabWidget*>();
    QVERIFY(tabs != nullptr);
    tabs->setCurrentIndex(1);
    QApplication::processEvents();
    QListWidget* const placed_list = tabs->widget(1)->findChild<QListWidget*>();
    QVERIFY(placed_list != nullptr);
    QCOMPARE(placed_list->count(), 2);
    QVERIFY(placed_list->item(0)->text().contains(QStringLiteral("Player")));
    QVERIFY(placed_list->item(1)->text().contains(QStringLiteral("Enemy")));

    MapWidget* const map_widget = win->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->enableDisplayEntities(true);
    map_widget->setMode(MapWidget::ENTITY_MODE);
    map_widget->setActiveEntityTypeId(types[1].typeId);
    map_widget->repaint();

    // Right-drag in ENTITY_MODE must not start a selection marquee.
    QMouseEvent rpress(
        QEvent::MouseButtonPress,
        QPointF(24.0, 24.0),
        QPointF(24.0, 24.0),
        Qt::RightButton,
        Qt::RightButton,
        Qt::NoModifier);
    QMouseEvent rmove(
        QEvent::MouseMove,
        QPointF(64.0, 64.0),
        QPointF(64.0, 64.0),
        Qt::NoButton,
        Qt::RightButton,
        Qt::NoModifier);
    QMouseEvent rrelease(
        QEvent::MouseButtonRelease,
        QPointF(64.0, 64.0),
        QPointF(64.0, 64.0),
        Qt::RightButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(map_widget, &rpress);
    QApplication::sendEvent(map_widget, &rmove);
    QApplication::sendEvent(map_widget, &rrelease);
    QCOMPARE(map_widget->selectedCellRect().size(), QSize(1, 1));
}

void TestGuiWorkflows::testAnimationsKeyMapsProfilesAndViceDialog()
{
    MainWindow* const win = MainWindow::getInstance();
    State st;
    vchar64::AnimationSet anims;
    anims.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("Water Shimmer"),
        1U,
        { { 1U, 8U }, { 2U, 8U }, { 3U, 8U } },
        true,
    });
    anims.charCycles.push_back(vchar64::CharCycleAnimation {
        QStringLiteral("Waterfall Flow"),
        4U,
        vchar64::CycleDirection::kDown,
        4U,
        false,
    });
    st.setAnimationSetDirect(anims);

    AnimationEditorDialog adlg(&st, win);
    adlg.show();
    QApplication::processEvents();
    QCOMPARE(adlg.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(adlg.animationSet().charCycles.size(), size_t { 1U });

    KeyMapEditorDialog kmdlg(&st, win);
    kmdlg.show();
    QApplication::processEvents();
    QCOMPARE(kmdlg.keyMapConfig().preset, vchar64::KeyMapPreset::kC64UpperScreen);

    HardwareProfileDialog hpdlg(&st, win);
    hpdlg.show();
    QApplication::processEvents();
    QCOMPARE(hpdlg.selectedPlatform(), vchar64::HardwarePlatform::kC64VicII);

    QTemporaryDir vsf_dir;
    QVERIFY(vsf_dir.isValid());
    const QString vsf_test_path = vsf_dir.filePath(QStringLiteral("test_sprites.vsf"));
    QVERIFY(WriteDemoViceSnapshot(vsf_test_path));
    ImportVICEDialog vdlg(win);
    vdlg.setFilepath(vsf_test_path);
    vdlg.show();
    QApplication::processEvents();
    QVERIFY(vdlg.previewState() != nullptr);
    QCOMPARE(vdlg.previewState()->spriteBank().sprites.size(), size_t { 4U });
    QCOMPARE(vdlg.previewState()->spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
    bool found_sprite_summary = false;
    for (const QLabel* const lbl : vdlg.findChildren<QLabel*>()) {
        if (lbl->text().contains(QStringLiteral("4 active VIC"))) {
            found_sprite_summary = true;
            break;
        }
    }
    QVERIFY2(found_sprite_summary, "ImportVICEDialog must update sprite preview summary on initial .vsf load");
}

void TestGuiWorkflows::testBundledDemoExamplesLoadCleanly()
{
    const QString examples_dir = QStringLiteral(SOURCE_DIR "/examples");

    // 1. Commando L1 Complete (Materials, Sprites, Entities, Trigger Zone, Flexi-Grid, Animations)
    {
        const QString p = examples_dir + QStringLiteral("/demo_commando_l1_complete.vchar64proj");
        QVERIFY2(QFileInfo::exists(p), qPrintable(p));
        State st;
        const auto res = StateImport::loadVChar64(st, p);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QVERIFY(st.hasSprites());
        QCOMPARE(st.spriteBank().sprites.size(), size_t { 4U });
        QCOMPARE(st.spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
        QVERIFY(st.hasEntityData());
        QCOMPARE(st.entityLayer().entities.size(), size_t { 4U });
        QCOMPARE(st.entityLayer().zones.size(), size_t { 1U });
        QVERIFY(st.hasAnimations());
        QVERIFY(st.flexiGrid().enabled);
        QCOMPARE(st.materialPalette().nameForId(6), QStringLiteral("Bridge"));
    }

    // 2. Dungeon Terrains (16-pattern Edge 4-bit Stone Wall + painted fortress)
    {
        const QString p = examples_dir + QStringLiteral("/demo_dungeon_terrains.vchar64proj");
        QVERIFY2(QFileInfo::exists(p), qPrintable(p));
        State st;
        const auto res = StateImport::loadVChar64(st, p);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QVERIFY(st.hasTerrainSets());
        QCOMPARE(st.terrainSets()[0].tileMasks.size(), size_t { 16U });
    }

    // 3. TrueType Proportional Font + Optical Kerning
    {
        const QString p = examples_dir + QStringLiteral("/demo_ttf_proportional_font.vchar64proj");
        QVERIFY2(QFileInfo::exists(p), qPrintable(p));
        State st;
        const auto res = StateImport::loadVChar64(st, p);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QVERIFY(st.fontKerning().enabled);
        QVERIFY(!st.fontKerning().glyphs.empty());
    }

    // 4. Atari 8-bit ANTIC Hardware Profile + Key Map
    {
        const QString p = examples_dir + QStringLiteral("/demo_atari_antic_profile.vchar64proj");
        QVERIFY2(QFileInfo::exists(p), qPrintable(p));
        State st;
        const auto res = StateImport::loadVChar64(st, p);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(st.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
        QCOMPARE(st.keyMapConfig().preset, vchar64::KeyMapPreset::kAtari8BitInternal);
    }

    // 5. VICE Snapshot Rip (Charset + Screen RAM + 4 Active Sprites + Overlay + Linked Entities)
    {
        const QString p = examples_dir + QStringLiteral("/demo_vice_snapshot_rip.vchar64proj");
        QVERIFY2(QFileInfo::exists(p), qPrintable(p));
        State st;
        const auto res = StateImport::loadVChar64(st, p);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(st.spriteBank().sprites.size(), size_t { 4U });
        QCOMPARE(st.spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
        QCOMPARE(st.entityLayer().entities.size(), size_t { 3U });
    }
}

void TestGuiWorkflows::testCaptureDocumentationScreenshots()
{
    if (qgetenv("VCHAR64_CAPTURE_SCREENSHOTS_DIR").isEmpty()
        && qgetenv("VCHAR64_EXPORT_DEMO_EXAMPLES_DIR").isEmpty()) {
        QSKIP("Set VCHAR64_CAPTURE_SCREENSHOTS_DIR or VCHAR64_EXPORT_DEMO_EXAMPLES_DIR to capture docs assets.");
    }

    // Start from a pristine single-tab MainWindow so screenshots are clean.
    MainWindow::deleteInstance();
    MainWindow* const win = MainWindow::getInstance();
    win->resize(1340, 860);
    win->show();
    QApplication::processEvents();

    // 1. Load real C64 Commando Level 1 example for rich, authentic C64 visuals!
    const QString commando_path = QStringLiteral(SOURCE_DIR "/examples/game_commando_l1.vchar64proj");
    QVERIFY2(QFileInfo::exists(commando_path), qPrintable(commando_path));

    auto commando = std::make_unique<State>();
    const auto loaded = StateImport::loadVChar64(*commando, commando_path);
    QVERIFY2(loaded.isOk(), qPrintable(loaded.errorMessage()));
    State* const st = commando.get();

    // Populate Materials on Commando's visible terrain chars so Material Vision shines!
    vchar64::MaterialPalette mat_pal = vchar64::MaterialPalette::makeDefault();
    mat_pal.entries[6].name = QStringLiteral("Bridge");
    mat_pal.entries[6].color = QColor(155, 89, 245, 255);
    mat_pal.entries[7].name = QStringLiteral("Bunker");
    mat_pal.entries[7].color = QColor(245, 224, 66, 255);
    st->setMaterialPaletteDirect(mat_pal);

    // Assign realistic collision materials to non-empty characters across the Commando charset.
    for (int c = 1; c < st->activeCharCount(); ++c) {
        if (c % 11 == 0) {
            st->setCharMaterialDirect(c, 3U); // Hazard
        } else if (c % 7 == 0) {
            st->setCharMaterialDirect(c, 4U); // Water
        } else if (c % 5 == 0) {
            st->setCharMaterialDirect(c, 5U); // Ladder / Cover
        } else if (c % 3 == 0) {
            st->setCharMaterialDirect(c, 1U); // Solid
        }
    }

    // Attach our hand-crafted C64 hardware sprites & entity archetypes right in the visible archway!
    st->setSpriteBankDirect(BuildDemoSpriteBank());
    std::vector<vchar64::EntityType> etypes = vchar64::MakeDefaultEntityTypes();
    etypes[0].spriteIndex = 0; // Player -> Hero Fill + Hero Outline
    etypes[1].spriteIndex = 2; // Enemy -> Enemy Guard
    etypes[2].spriteIndex = 3; // Item -> Power Star

    vchar64::MapEntityLayer elayer;
    // Commando Level 1 centers vertically around rows 92..112 (archway & palm trees).
    elayer.entities.push_back(vchar64::MapEntity { 21U, 102U, etypes[0].typeId, { 0U, 0U, 0U, 0U } });
    elayer.entities.push_back(vchar64::MapEntity { 12U, 99U, etypes[1].typeId, { 2U, 1U, 0U, 0U } });
    elayer.entities.push_back(vchar64::MapEntity { 28U, 99U, etypes[1].typeId, { 1U, 0U, 0U, 0U } });
    elayer.entities.push_back(vchar64::MapEntity { 22U, 96U, etypes[2].typeId, { 10U, 0U, 0U, 0U } });
    elayer.zones.push_back(vchar64::MapTriggerZone { 14U, 94U, 14U, 8U, 1U, QStringLiteral("Archway Ambush") });
    st->setEntityDataDirect(etypes, std::vector<vchar64::MapEntityLayer> { elayer });

    // Configure Animations on Commando tiles/chars
    vchar64::AnimationSet anims;
    anims.videoStandard = vchar64::VideoStandard::kPal50Hz;
    anims.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("Palm Wind"),
        1U,
        { { 1U, 10U }, { 2U, 10U }, { 3U, 10U } },
        true,
    });
    anims.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("Water Ripples"),
        4U,
        { { 4U, 8U }, { 5U, 8U } },
        false,
    });
    anims.charCycles.push_back(vchar64::CharCycleAnimation {
        QStringLiteral("River Scroll"),
        12U,
        vchar64::CycleDirection::kDown,
        4U,
        true,
    });
    st->setAnimationSetDirect(anims);

    // Enable Flexi-Grid room boundaries and export the complete Commando showcase example.
    State::FlexiGridConfig fg;
    fg.enabled = true;
    fg.roomSize = QSize(10, 6);
    fg.showRoomIndices = true;
    st->setFlexiGridDirect(fg);
    SaveDemoExampleIfRequested(*st, QStringLiteral("demo_commando_l1_complete.vchar64proj"));

    // Open the saved showcase project via MainWindow::openFile() so the tab displays its real filename.
    QTemporaryDir demo_tmp;
    QVERIFY(demo_tmp.isValid());
    const QString commando_demo_path = demo_tmp.filePath(QStringLiteral("demo_commando_l1_complete.vchar64proj"));
    QVERIFY(st->saveProject(commando_demo_path).isOk());
    QVERIFY(win->openFile(commando_demo_path));
    QApplication::processEvents();
    State* const open_commando = win->findChild<ActiveDocumentRelay*>()->activeState();
    QVERIFY(open_commando != nullptr);

    MapWidget* const map_widget = win->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    fg.enabled = false;
    open_commando->setFlexiGridDirect(fg);
    map_widget->enableDisplayEntities(false);
    map_widget->enableMaterialVision(false);
    map_widget->enableCrtPreview(false);
    map_widget->setZoomFactor(2.0, std::nullopt);
    QApplication::processEvents();

    // Shot 1: Main Workspace (clean C64 Commando Level 1)
    SaveScreenshotIfRequested(win, QStringLiteral("screenshot_workspace.png"));

    // Shot 2: Material Vision enabled across Map, Tileset, and Charset!
    open_commando->setCharIndex(3); // Material 1: Solid so Charset toolbar combobox displays "■ 1: Solid"
    for (QAction* act : win->findChildren<QAction*>()) {
        if (act->text() == QStringLiteral("Material Vision")) {
            act->setChecked(true);
            break;
        }
    }
    QApplication::processEvents();
    SaveScreenshotIfRequested(win, QStringLiteral("screenshot_material_vision.png"));
    for (QAction* act : win->findChildren<QAction*>()) {
        if (act->text() == QStringLiteral("Material Vision")) {
            act->setChecked(false);
            break;
        }
    }

    // Shot 3: Material Palette Dialog
    {
        MaterialPaletteDialog mdlg(open_commando->materialPalette(), win);
        mdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&mdlg, QStringLiteral("screenshot_material_dialog.png"));
    }

    // Shot 4: Entities + Bound C64 Hardware Sprites + Flexi-Grid Rooms on Map
    fg.enabled = true;
    open_commando->setFlexiGridDirect(fg);
    map_widget->enableDisplayEntities(true);
    for (QAction* act : win->findChildren<QAction*>()) {
        if (act->text() == QStringLiteral("Entities")) {
            act->trigger();
            break;
        }
    }
    QApplication::processEvents();
    SaveScreenshotIfRequested(win, QStringLiteral("screenshot_entities_sprites.png"));

    // Shot 5: CRT / PAL Chroma Preview
    fg.enabled = false;
    open_commando->setFlexiGridDirect(fg);
    map_widget->enableDisplayEntities(false);
    for (QAction* act : win->findChildren<QAction*>()) {
        if (act->text() == QStringLiteral("Select")) {
            act->trigger();
            break;
        }
    }
    map_widget->enableCrtPreview(true);
    QApplication::processEvents();
    SaveScreenshotIfRequested(win, QStringLiteral("screenshot_crt_preview.png"));
    map_widget->enableCrtPreview(false);

    // Shot 6: Hardware Sprite Editor Dialog
    {
        SpriteEditorDialog sdlg(open_commando, win);
        sdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&sdlg, QStringLiteral("screenshot_sprite_editor.png"));
    }

    // Shot 7: Entity Editor Dialog (with live Preview Sprite dropdown!)
    {
        EntityEditorDialog edlg(open_commando, win);
        edlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&edlg, QStringLiteral("screenshot_entity_editor.png"));
    }

    // Shot 8: Animation Editor Dialog
    {
        AnimationEditorDialog adlg(open_commando, win);
        adlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&adlg, QStringLiteral("screenshot_animation_editor.png"));
    }

    // Shot 9: Key Map Editor Dialog
    {
        KeyMapEditorDialog kmdlg(open_commando, win);
        kmdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&kmdlg, QStringLiteral("screenshot_keymap_editor.png"));
    }

    // Shot 10: Target Hardware Profile Dialog (Atari 8-bit ANTIC/GTIA based on existing Atari font)
    {
        auto atari_st = std::make_unique<State>();
        const QString atari_src = QStringLiteral(SOURCE_DIR "/examples/font_hero_atari_1x1.vchar64proj");
        QVERIFY2(QFileInfo::exists(atari_src), qPrintable(atari_src));
        QVERIFY(StateImport::loadVChar64(*atari_st, atari_src).isOk());
        atari_st->setHardwarePlatformDirect(vchar64::HardwarePlatform::kAtari8BitAntic);
        vchar64::KeyMapConfig atari_km;
        atari_km.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        atari_km.customTable = vchar64::BuildKeyMapPresetTable(atari_km.preset);
        atari_st->setKeyMapConfigDirect(atari_km);
        SaveDemoExampleIfRequested(*atari_st, QStringLiteral("demo_atari_antic_profile.vchar64proj"));

        HardwareProfileDialog hpdlg(atari_st.get(), win);
        hpdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&hpdlg, QStringLiteral("screenshot_hardware_profile.png"));
    }

    // Shot 11: Upgraded VICE Snapshot Ripper Dialog (loaded with a live C64 .vsf + active sprites + entities!)
    {
        QTemporaryDir vsf_tmp;
        QVERIFY(vsf_tmp.isValid());
        const QString vsf_path = vsf_tmp.filePath(QStringLiteral("demo_c64.vsf"));
        QVERIFY(WriteDemoViceSnapshot(vsf_path));
        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(vsf_path);
        for (QCheckBox* cb : vdlg.findChildren<QCheckBox*>()) {
            if (cb->text() == QStringLiteral("Entities")) {
                cb->setChecked(true);
                break;
            }
        }
        vdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&vdlg, QStringLiteral("screenshot_vice_ripper.png"));

        // Save the full ripped project (including active VIC sprites + linked entities) as a demo example!
        QFile vsf_file(vsf_path);
        std::vector<uint8_t> ram(65536U, 0U);
        std::array<uint8_t, 1024> cram { };
        std::array<uint8_t, 64> vregs { };
        uint16_t cs_addr = 0x2000U;
        uint16_t sr_addr = 0x0400U;
        QVERIFY(StateImport::parseVICESnapshot(vsf_file, ram.data(), &cs_addr, &sr_addr, cram.data(), vregs.data()).isOk());
        ViceRipConfig rip_cfg;
        rip_cfg.charsetOrBitmapAddress = cs_addr;
        rip_cfg.screenRamAddress = sr_addr;
        rip_cfg.colorRamAddress = -1;
        rip_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        rip_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        rip_cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        rip_cfg.placeActiveSpritesAsEntities = true;
        State ripped_state;
        QVERIFY(StateImport::ripFromViceSnapshot(ripped_state, ram.data(), cram.data(), vregs.data(), rip_cfg).isOk());
        SaveDemoExampleIfRequested(ripped_state, QStringLiteral("demo_vice_snapshot_rip.vchar64proj"));
    }

    // Shot 12 & 13: TrueType Font Import Dialog + Font Kerning Editor + exact imported TTF project!
    {
        ImportFontDialog fdlg(win);
        const QString ttf_path = QStringLiteral("/System/Library/Fonts/Supplemental/Arial Bold.ttf");
        if (QFileInfo::exists(ttf_path)) {
            fdlg.setFontFilepath(ttf_path);
        }
        // Configure exact 2x2 Hi-Res Alphanumeric proportional font with Optical kerning.
        QComboBox* const preset_combo = fdlg.findChild<QComboBox*>(QStringLiteral("comboPreset"));
        QVERIFY(preset_combo != nullptr);
        preset_combo->setCurrentIndex(1); // Alphanumeric
        QSpinBox* const height_spin = fdlg.findChild<QSpinBox*>(QStringLiteral("spinTileHeight"));
        QVERIFY(height_spin != nullptr);
        height_spin->setValue(2);
        fdlg.show();
        QTest::qWait(120);
        QApplication::processEvents();
        SaveScreenshotIfRequested(&fdlg, QStringLiteral("screenshot_import_ttf.png"));

        // Click Import directly so the saved .vchar64proj and FontKerningDialog match the dialog 100%!
        QPushButton* const import_btn = fdlg.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QVERIFY(import_btn != nullptr);
        QVERIFY(import_btn->isEnabled());
        import_btn->click();
        QApplication::processEvents();

        std::unique_ptr<State> ttf_state = fdlg.takeImportedState();
        QVERIFY(ttf_state != nullptr);
        SaveDemoExampleIfRequested(*ttf_state, QStringLiteral("demo_ttf_proportional_font.vchar64proj"));

        FontKerningDialog kdlg(ttf_state.get(), win);
        kdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&kdlg, QStringLiteral("screenshot_font_kerning.png"));
    }

    // Shot 14: Classic 2x2 Multicolor Font / Charset Editing (honoring VChar64's charset editor roots!)
    {
        MainWindow::deleteInstance();
        MainWindow* const cs_win = MainWindow::getInstance();
        cs_win->resize(1340, 860);
        cs_win->show();
        const QString chrome_path = QStringLiteral(SOURCE_DIR "/examples/font_subchrist_chrome_2x2.vchar64proj");
        QVERIFY2(QFileInfo::exists(chrome_path), qPrintable(chrome_path));
        QVERIFY(cs_win->openFile(chrome_path));
        State* const cs_state = cs_win->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(cs_state != nullptr);
        cs_state->setTileIndex(1); // Iconic multicolor 'A' chrome glyph
        for (QAction* act : cs_win->findChildren<QAction*>()) {
            if (act->text() == QStringLiteral("Charset Design")) {
                act->trigger();
                break;
            }
        }
        QApplication::processEvents();
        SaveScreenshotIfRequested(cs_win, QStringLiteral("screenshot_charset_editing.png"));
    }

    // Shot 15: Classic 1x1 Extended Color Mode (ECM) Charset Editing (existing untouched example)
    {
        MainWindow::deleteInstance();
        MainWindow* const ecm_win = MainWindow::getInstance();
        ecm_win->resize(1340, 860);
        ecm_win->show();
        const QString ecm_path = QStringLiteral(SOURCE_DIR "/examples/game_hero_ecm.vchar64proj");
        QVERIFY2(QFileInfo::exists(ecm_path), qPrintable(ecm_path));
        QVERIFY(ecm_win->openFile(ecm_path));
        State* const ecm_state = ecm_win->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(ecm_state != nullptr);
        // Select a richly detailed 8x8 ECM character glyph for the Tile Inspector preview.
        int best_char = 1;
        int best_score = -1;
        for (int c = 1; c < 64; ++c) {
            const uint8_t* const glyph = ecm_state->getCharAtIndex(c);
            int set_bits = 0;
            for (int r = 0; r < 8; ++r) {
                set_bits += std::popcount(glyph[r]);
            }
            const int score = 64 - std::abs(set_bits - 32);
            if (set_bits > 0 && score > best_score) {
                best_score = score;
                best_char = c;
            }
        }
        ecm_state->setCharIndex(best_char);
        for (QAction* act : ecm_win->findChildren<QAction*>()) {
            if (act->text() == QStringLiteral("Charset Design")) {
                act->trigger();
                break;
            }
        }
        QApplication::processEvents();
        SaveScreenshotIfRequested(ecm_win, QStringLiteral("screenshot_charset_1x1_ecm.png"));
    }

    // Shot 16 & 17: Terrain Editor + Autotiled Dungeon Painted Live on Map!
    auto dungeon_doc = BuildDungeonTerrainDemoState();
    State* const dst = dungeon_doc.get();

    // Paint a connected fortress outline + cross-corridor using the real Terrain solver!
    const vchar64::TerrainSet& wall_set = dst->terrainSets()[0];
    const auto paint_wall = [&](int x, int y) {
        const auto updates = vchar64::ComputeTerrainPaintUpdates(
            dst->map(), dst->getMapSize(), dst->maxTiles(), wall_set, QPoint(x, y), 1U, false);
        std::vector<State::MapCellEdit> edits;
        for (const auto& u : updates) {
            edits.push_back(State::MapCellEdit { u.coord, u.tileIndex, false, 15U, false, State::kDefaultScreenColor });
        }
        if (!edits.empty()) {
            dst->mapPaintCells(edits, false, QStringLiteral("Paint Terrain"));
        }
    };
    for (int x = 10; x <= 29; ++x) {
        paint_wall(x, 6);
        paint_wall(x, 18);
    }
    for (int y = 6; y <= 18; ++y) {
        paint_wall(10, y);
        paint_wall(29, y);
    }
    for (int y = 6; y <= 18; ++y) {
        if (y != 12) {
            paint_wall(19, y);
        }
    }
    for (int x = 19; x <= 29; ++x) {
        if (x != 24) {
            paint_wall(x, 12);
        }
    }

    SaveDemoExampleIfRequested(*dst, QStringLiteral("demo_dungeon_terrains.vchar64proj"));

    const QString dungeon_demo_path = demo_tmp.filePath(QStringLiteral("demo_dungeon_terrains.vchar64proj"));
    QVERIFY(dst->saveProject(dungeon_demo_path).isOk());

    MainWindow::deleteInstance();
    MainWindow* const terrain_win = MainWindow::getInstance();
    terrain_win->resize(1340, 860);
    terrain_win->show();
    QVERIFY(terrain_win->openFile(dungeon_demo_path));
    if (State* const terrain_open_state = terrain_win->findChild<ActiveDocumentRelay*>()->activeState()) {
        terrain_open_state->setTileIndex(15); // 4-way stone wall brick junction in Tile Inspector
    }
    QApplication::processEvents();
    for (QAction* act : terrain_win->findChildren<QAction*>()) {
        if (act->text() == QStringLiteral("Terrain")) {
            act->trigger();
            break;
        }
    }
    MapWidget* const terrain_map_widget = terrain_win->findChild<MapWidget*>();
    QVERIFY(terrain_map_widget != nullptr);
    terrain_map_widget->setZoomFactor(2.5, std::nullopt);
    QApplication::processEvents();
    SaveScreenshotIfRequested(terrain_win, QStringLiteral("screenshot_terrain_painted.png"));

    {
        State* const terrain_state = terrain_win->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(terrain_state != nullptr);
        TerrainEditorDialog tdlg(*terrain_state, terrain_win);
        tdlg.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&tdlg, QStringLiteral("screenshot_terrain_editor.png"));
    }
}

QTEST_MAIN(TestGuiWorkflows)
#include "tst_gui_workflows.moc"
