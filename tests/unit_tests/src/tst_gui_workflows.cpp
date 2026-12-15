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
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMouseEvent>
#include <QPalette>
#include <QPixmap>
#include <QProxyStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QtEndian>
#include <QtTest>

#include "animationeditordialog.h"
#include "colorrectwidget.h"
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
#include "importimagedialog.h"
#include "importimagepreviewwidget.h"
#include "importkoaladialog.h"
#include "importvicedialog.h"
#include "keymapeditordialog.h"
#include "mainwindow.h"
#include "mapwidget.h"
#include "materialpalettedialog.h"
#include "palette.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "spriteeditordialog.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "terraineditordialog.h"
#include "ui/activedocumentrelay.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/vicediscoverysidebar.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicetilestab.h"
#include "vice_ui/viceviewportcanvas.h"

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

// QProxyStyle simulating single-click-activate themes (e.g., KDE Breeze) where
// QAbstractItemView emits both itemClicked() and itemActivated() on one click.
class SingleClickActivateProxyStyle final : public QProxyStyle {
public:
    explicit SingleClickActivateProxyStyle(QStyle* base_style)
        : QProxyStyle(base_style)
    {
    }

    int styleHint(
        StyleHint hint,
        const QStyleOption* option = nullptr,
        const QWidget* widget = nullptr,
        QStyleHintReturn* return_data = nullptr) const override
    {
        if (hint == QStyle::SH_ItemView_ActivateItemOnSingleClick) {
            return 1;
        }
        return QProxyStyle::styleHint(hint, option, widget, return_data);
    }
};

struct ScopedDarkFusionThemeRestore {
    ~ScopedDarkFusionThemeRestore() { ApplyDarkFusionTheme(); }
};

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

    vchar64::vice::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", 19);
    hdr.major = 1U;
    hdr.minor = 1U;
    std::memcpy(hdr.machine, "C64", 3);
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    auto write_module = [&](const char* name, const void* payload, size_t payload_size) {
        vchar64::vice::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1);
        mod.major = 1U;
        mod.minor = 1U;
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_size));
        out.write(reinterpret_cast<const char*>(&mod), sizeof(mod));
        out.write(reinterpret_cast<const char*>(payload), static_cast<qint64>(payload_size));
    };

    auto c64mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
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

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U; // VIC bank 0 ($0000..$3FFF)
    write_module("CIA2", &cia2, sizeof(cia2));

    auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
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

// Writes a valid synthetic C64 VICE .vsf snapshot with configurable VIC-II
// video mode, sprite enable mask, and optional Bitmap Multicolor test cells.
[[nodiscard]] bool WriteSyntheticViceSnapshot(
    const QString& path,
    bool bitmap_multicolor,
    uint8_t sprite_enable_mask)
{
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        return false;
    }

    vchar64::vice::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", 19);
    hdr.major = 1U;
    hdr.minor = 1U;
    std::memcpy(hdr.machine, "C64", 3);
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    auto write_module = [&](const char* name, const void* payload, size_t payload_size) {
        vchar64::vice::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1);
        mod.major = 1U;
        mod.minor = 1U;
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_size));
        out.write(reinterpret_cast<const char*>(&mod), sizeof(mod));
        out.write(reinterpret_cast<const char*>(payload), static_cast<qint64>(payload_size));
    };

    auto c64mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64mem.get(), 0, sizeof(*c64mem));
    if (bitmap_multicolor) {
        // Cell 0 ($2000..$2007) and Cell 1 ($2008..$200F) filled with pen 01 (0x55 = Screen RAM hi nibble)
        // so distinct Screen RAM bytes at $0400 / $0401 must render distinct colors in Tab 1 Charset preview.
        std::memset(c64mem->ram + 0x2000, 0x55, 8);
        std::memset(c64mem->ram + 0x2008, 0x55, 8);
        c64mem->ram[0x0400] = 0x23U; // Cell 0: hi nibble = 2 (Red), lo nibble = 3 (Cyan)
        c64mem->ram[0x0401] = 0x57U; // Cell 1: hi nibble = 5 (Green), lo nibble = 7 (Yellow)
        c64mem->ram[0xF800] = 0xAAU; // Sentinel for aligned upper-bound bitmap rip ($F800)
        c64mem->ram[0xFC00] = 0x46U; // Sentinel for aligned upper-bound screen rip ($FC00)
        c64mem->ram[0xFFFF] = 0x33U; // Distinct byte at $FFFF to catch upper-bound desync
    } else {
        std::memset(c64mem->ram + 0x2000, 0xAA, 2048);
        std::memset(c64mem->ram + 0x0400, 0x20, 1000);
    }
    write_module("C64MEM", c64mem.get(), sizeof(*c64mem));

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U; // VIC bank 0
    write_module("CIA2", &cia2, sizeof(cia2));

    auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
    std::memset(vic.get(), 0, sizeof(*vic));
    vic->registers[0x11] = bitmap_multicolor ? 0x3BU : 0x1BU;
    vic->registers[0x15] = sprite_enable_mask;
    vic->registers[0x16] = bitmap_multicolor ? 0x18U : 0x08U;
    vic->registers[0x18] = bitmap_multicolor ? 0x1CU : 0x18U;
    vic->registers[0x21] = 0U;
    vic->registers[0x22] = 11U;
    vic->registers[0x23] = 12U;
    for (size_t i = 0U; i < 1024U; ++i) {
        vic->color_ram[i] = 1U;
    }
    write_module("VIC-II", vic.get(), sizeof(*vic));
    return true;
}

// Writes a synthetic SEUCK C64 VICE .vsf snapshot where CIA2 points to VIC Bank 0
// while SEUCK Screen RAM sits at $EC00 (Bank 3) with one active sprite pointer.
[[nodiscard]] bool WriteSyntheticSeuckViceSnapshot(const QString& path, uint8_t sprite0_ptr)
{
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        return false;
    }

    vchar64::vice::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", 19);
    hdr.major = 1U;
    hdr.minor = 1U;
    std::memcpy(hdr.machine, "C64", 3);
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    auto write_module = [&](const char* name, const void* payload, size_t payload_size) {
        vchar64::vice::VICESnapshotModule mod { };
        std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1);
        mod.major = 1U;
        mod.minor = 1U;
        mod.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(mod) + payload_size));
        out.write(reinterpret_cast<const char*>(&mod), sizeof(mod));
        out.write(reinterpret_cast<const char*>(payload), static_cast<qint64>(payload_size));
    };

    auto c64mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64mem.get(), 0, sizeof(*c64mem));
    constexpr char kSeuckSig[] = "PRESS FIRE TO COMMENCE SUPADEATH";
    std::memcpy(c64mem->ram + 0x3FDC, kSeuckSig, sizeof(kSeuckSig) - 1U);
    c64mem->ram[0xEC00U + 0x03F8U] = sprite0_ptr;
    const uint32_t spr_addr = (0xC000U + static_cast<uint32_t>(sprite0_ptr) * 64U) & 0xFFFFU;
    c64mem->ram[spr_addr] = 0xFFU;
    write_module("C64MEM", c64mem.get(), sizeof(*c64mem));

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U; // VIC bank 0 ($0000), intentionally differing from SEUCK $EC00 (bank 3)
    write_module("CIA2", &cia2, sizeof(cia2));

    auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
    std::memset(vic.get(), 0, sizeof(*vic));
    vic->registers[0x11] = 0x1BU;
    vic->registers[0x15] = 0x01U; // Sprite 0 active
    vic->registers[0x16] = 0x08U;
    vic->registers[0x18] = 0x14U;
    vic->registers[0x00] = 100U;
    vic->registers[0x01] = 100U;
    vic->registers[0x27] = 1U;
    write_module("VIC-II", vic.get(), sizeof(*vic));
    return true;
}

// RAII guard isolating live QSettings VICE snapshot path, snapshot directory,
// dialog geometry, sidebar visibility, and any test-created VICE rip presets
// so GUI tests never pollute user preferences.
class ScopedVicePreferencesGuard {
public:
    ScopedVicePreferencesGuard()
        : _oldLastSnapshotPath(Preferences::getInstance().getLastViceSnapshotPath())
        , _oldSnapshotDir(Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot))
        , _oldLastDir(Preferences::getInstance().getLastUsedDirectory())
        , _oldViceDialogGeometry(Preferences::getInstance().getViceDialogGeometry())
        , _oldViceSidebarVisible(Preferences::getInstance().getViceSidebarVisible())
    {
    }

    ~ScopedVicePreferencesGuard()
    {
        Preferences& prefs = Preferences::getInstance();
        for (const QString& preset_name : _trackedPresets) {
            prefs.deleteViceRipPreset(preset_name);
        }
        prefs.setLastDirectory(Preferences::FileDialogKind::Snapshot, _oldSnapshotDir);
        prefs.setLastUsedDirectory(_oldLastDir);
        prefs.setLastViceSnapshotPath(_oldLastSnapshotPath);
        prefs.setViceDialogGeometry(_oldViceDialogGeometry);
        prefs.setViceSidebarVisible(_oldViceSidebarVisible);
    }

    ScopedVicePreferencesGuard(const ScopedVicePreferencesGuard&) = delete;
    ScopedVicePreferencesGuard& operator=(const ScopedVicePreferencesGuard&) = delete;

    void trackPreset(const QString& name)
    {
        _trackedPresets.append(name);
    }

private:
    QString _oldLastSnapshotPath;
    QString _oldSnapshotDir;
    QString _oldLastDir;
    QByteArray _oldViceDialogGeometry;
    bool _oldViceSidebarVisible = true;
    QStringList _trackedPresets;
};

// Minimal parent widget counting mousePressEvent deliveries to verify
// ColorRectWidget::mousePressEvent bubbling when clicked() is unconnected.
class ClickCountingParent : public QWidget {
public:
    explicit ClickCountingParent(QWidget* parent = nullptr)
        : QWidget(parent)
    {
    }

    int parentClicks = 0;

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        ++parentClicks;
        event->accept();
    }
};

// Clicks `swatch`, verifies that a modal `SelectColorDialog` opens, clicks
// swatch `pick_color_index` inside it, confirms `getSelectedColor()`, and accepts.
[[nodiscard]] bool VerifySwatchOpensSelectColorDialog(QWidget* swatch, int pick_color_index)
{
    if (swatch == nullptr) {
        return false;
    }

    bool opened = false;
    bool color_matched = false;
    QTimer::singleShot(0, [pick_color_index, &opened, &color_matched]() {
        auto* const picker = qobject_cast<SelectColorDialog*>(QApplication::activeModalWidget());
        if (picker == nullptr) {
            return;
        }
        opened = true;
        const QString target_name = (pick_color_index == 0)
            ? QStringLiteral("widget")
            : QStringLiteral("widget_%1").arg(pick_color_index + 1);
        if (auto* const color_cell = picker->findChild<ColorRectWidget*>(target_name)) {
            QTest::mouseClick(color_cell, Qt::LeftButton);
            color_matched = (picker->getSelectedColor() == pick_color_index);
        }
        picker->accept();
    });

    QTest::mouseClick(swatch, Qt::LeftButton);
    QApplication::processEvents();
    return opened && color_matched;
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
    void testColorRectWidgetEventPropagationAcrossImportDialogs();
    void testImportImagePreviewWidgetHoverAndWheelScrub();
    void testViceDialogModesColorPreservationPresetsAndCreateNew();
    void testSpriteEditorViceImportWorkflowAndPlaceholderSync();
    void testMainWindowViceIncrementalMergeUndoRedo();
    void testViceDialogTab3MapRipperRamboAndFullAssetMerge();
    void testViceStudioWidgetsStandalone();
    void testViceStudioDiscoveryCanvasCropC128AndAsyncTeardown();
    void testViceStudioPonytailAuditRegressions();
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

    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setLastViceSnapshotPath(QString());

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

    // Verify Hardware Telemetry Bar displays machine badge, VIC bank, and $D015 status.
    const QLabel* const line1 = vdlg.findChild<QLabel*>(QStringLiteral("telemetryLine1"));
    const QLabel* const line2 = vdlg.findChild<QLabel*>(QStringLiteral("telemetryLine2"));
    QVERIFY(line1 != nullptr);
    QVERIFY(line2 != nullptr);
    QVERIFY2(line1->text().contains(QStringLiteral("[C64]")), qPrintable(line1->text()));
    QVERIFY2(line1->text().contains(QStringLiteral("VIC Bank 0")), qPrintable(line1->text()));
    QVERIFY2(line2->text().contains(QStringLiteral("$D015=$0F")), qPrintable(line2->text()));
    QVERIFY2(line2->text().contains(QStringLiteral("4")), qPrintable(line2->text()));

    // Verify 4-tab QTabWidget displays "Hardware Sprites (4)" immediately while deferring
    // Tab 4's widget rows until Tab 4 becomes visible, then populates 4 checked items.
    QTabWidget* const vice_tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
    QVERIFY(vice_tabs != nullptr);
    QCOMPARE(vice_tabs->count(), 4);
    QCOMPARE(vice_tabs->tabText(3), QStringLiteral("Hardware Sprites (4)"));

    const QListWidget* const sprite_list = vdlg.findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
    QVERIFY(sprite_list != nullptr);
    QCOMPARE(sprite_list->count(), 0);
    vice_tabs->setCurrentIndex(3);
    QCOMPARE(sprite_list->count(), 4);
    for (int row = 0; row < sprite_list->count(); ++row) {
        QCOMPARE(sprite_list->item(row)->checkState(), Qt::Checked);
    }
}

void TestGuiWorkflows::testColorRectWidgetEventPropagationAcrossImportDialogs()
{
    // 1. Isolated ColorRectWidget propagation contract (Landmine #1).
    {
        ClickCountingParent parent;
        parent.resize(160, 80);
        auto* const swatch = new ColorRectWidget(&parent);
        swatch->setGeometry(10, 10, 60, 30);
        swatch->setColorIndex(5);
        swatch->setInteractive(true);
        parent.show();
        QApplication::processEvents();

        // Unconnected clicked(): do NOT attach QSignalSpy (which connects a slot).
        QTest::mouseClick(swatch, Qt::LeftButton);
        QCOMPARE(parent.parentClicks, 1);

        // Connected clicked(): event is handled and accepted (does not bubble).
        int clicked_count = 0;
        const QMetaObject::Connection conn = QObject::connect(
            swatch,
            &ColorRectWidget::clicked,
            &parent,
            [&clicked_count]() { ++clicked_count; });
        parent.parentClicks = 0;
        QTest::mouseClick(swatch, Qt::LeftButton);
        QCOMPARE(clicked_count, 1);
        QCOMPARE(parent.parentClicks, 0);
        QObject::disconnect(conn);

        // SHOW_PEN_MODE: emits penClicked and accepts without bubbling.
        swatch->setPen(State::PEN_BACKGROUND);
        QSignalSpy pen_spy(swatch, &ColorRectWidget::penClicked);
        parent.parentClicks = 0;
        QTest::mouseClick(swatch, Qt::LeftButton);
        QCOMPARE(pen_spy.count(), 1);
        QCOMPARE(pen_spy.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_BACKGROUND));
        QCOMPARE(parent.parentClicks, 0);
    }

    // 2. Live end-to-end swatch click propagation in ImportImageDialog,
    //    ImportFontDialog, ImportKoalaDialog, and SelectColorDialog.
    MainWindow* const win = MainWindow::getInstance();

    {
        ImportImageDialog img_dlg(win);
        img_dlg.show();
        QApplication::processEvents();
        ColorRectWidget* const d021_swatch = img_dlg.findChild<ColorRectWidget*>(QStringLiteral("widgetD021"));
        ColorRectWidget* const matte_swatch = img_dlg.findChild<ColorRectWidget*>(QStringLiteral("widgetAlphaMatte"));
        QVERIFY(d021_swatch != nullptr);
        QVERIFY(matte_swatch != nullptr);
        QVERIFY(VerifySwatchOpensSelectColorDialog(d021_swatch, 2));
        QVERIFY(VerifySwatchOpensSelectColorDialog(matte_swatch, 6));
    }

    {
        ImportFontDialog font_dlg(win);
        font_dlg.show();
        QApplication::processEvents();
        ColorRectWidget* const bg_swatch = font_dlg.findChild<ColorRectWidget*>(QStringLiteral("widgetBg"));
        QVERIFY(bg_swatch != nullptr);
        QVERIFY(VerifySwatchOpensSelectColorDialog(bg_swatch, 4));
    }

    {
        ImportKoalaDialog koala_dlg(win);
        const QString koa_path = QStringLiteral(SOURCE_DIR "/tests/pvm_logo_blue.koa");
        QVERIFY2(QFileInfo::exists(koa_path), qPrintable(koa_path));
        koala_dlg.setFilepath(koa_path);
        koala_dlg.show();
        QApplication::processEvents();
        ColorRectWidget* const d021_swatch = koala_dlg.findChild<ColorRectWidget*>(QStringLiteral("widgetD021"));
        QVERIFY(d021_swatch != nullptr);
        QVERIFY(d021_swatch->isEnabled());
        QVERIFY(VerifySwatchOpensSelectColorDialog(d021_swatch, 7));
    }
}

void TestGuiWorkflows::testImportImagePreviewWidgetHoverAndWheelScrub()
{
    ImportImagePreviewWidget preview;
    preview.resize(320, 320);
    QImage sample(160, 160, QImage::Format_ARGB32);
    sample.fill(Qt::blue);
    preview.setImage(sample);
    preview.show();
    QApplication::processEvents();

    // 1. Default-off safety: wheel events remain unaccepted when scrubbing is off.
    {
        QWheelEvent wheel_off(
            QPointF(160.0, 160.0),
            QPointF(160.0, 160.0),
            QPoint(0, 0),
            QPoint(0, 120),
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            false);
        wheel_off.setAccepted(false);
        QApplication::sendEvent(&preview, &wheel_off);
        QVERIFY(!wheel_off.isAccepted());
    }

    // 2. Hover tracking with _cellPixelSize = 16x16 and deduplication.
    preview.setCellPixelSize(QSize(16, 16));
    preview.setHoverTrackingEnabled(true);
    preview.resize(400, 320);
    QApplication::processEvents();

    QSignalSpy hover_spy(&preview, &ImportImagePreviewWidget::hoveredCellChanged);

    auto send_move = [&preview](qreal pos_x, qreal pos_y) {
        QMouseEvent move_ev(
            QEvent::MouseMove,
            QPointF(pos_x, pos_y),
            QPointF(pos_x, pos_y),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&preview, &move_ev);
    };

    // targetRect is centered at x in [40, 360], y in [0, 320], pitch = 32x32 screen px.
    send_move(40.0 + 32.0 * 2.0 + 5.0, 32.0 * 3.0 + 5.0);
    QCOMPARE(hover_spy.count(), 1);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(2, 3));

    // Same cell -> deduplicated (no duplicate signal).
    send_move(40.0 + 32.0 * 2.0 + 20.0, 32.0 * 3.0 + 20.0);
    QCOMPARE(hover_spy.count(), 1);

    // Outside targetRect (left letterbox margin) -> QPoint(-1, -1).
    send_move(10.0, 100.0);
    QCOMPARE(hover_spy.count(), 2);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

    // Back inside (0, 0), then leaveEvent -> QPoint(-1, -1).
    send_move(45.0, 5.0);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(0, 0));
    QEvent leave_ev(QEvent::Leave);
    QApplication::sendEvent(&preview, &leave_ev);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

    // Back inside (0, 0), then clearImage() -> QPoint(-1, -1).
    send_move(45.0, 5.0);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(0, 0));
    preview.clearImage();
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

    // Restore image, hover (0, 0), then setImage(QImage()) -> QPoint(-1, -1).
    preview.setImage(sample);
    send_move(45.0, 5.0);
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(0, 0));
    preview.setImage(QImage());
    QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

    // 3. macOS trackpad fractional wheel accumulation & accumulator reset on disable.
    preview.setImage(sample);
    preview.setWheelScrubEnabled(true);
    QSignalSpy wheel_spy(&preview, &ImportImagePreviewWidget::wheelStepped);

    auto send_wheel = [&preview](int delta_y) -> bool {
        QWheelEvent ev(
            QPointF(200.0, 160.0),
            QPointF(200.0, 160.0),
            QPoint(0, 0),
            QPoint(0, delta_y),
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            false);
        ev.setAccepted(false);
        QApplication::sendEvent(&preview, &ev);
        return ev.isAccepted();
    };

    QVERIFY(send_wheel(40));
    QCOMPARE(wheel_spy.count(), 0);
    QVERIFY(send_wheel(40));
    QCOMPARE(wheel_spy.count(), 0);
    QVERIFY(send_wheel(40));
    QCOMPARE(wheel_spy.count(), 1);
    QCOMPARE(wheel_spy.takeFirst().at(0).toInt(), 1);

    // Partial negative delta followed by disable/re-enable resets accumulator.
    QVERIFY(send_wheel(-60));
    QCOMPARE(wheel_spy.count(), 0);
    preview.setWheelScrubEnabled(false);
    preview.setWheelScrubEnabled(true);
    QVERIFY(send_wheel(-60));
    QCOMPARE(wheel_spy.count(), 0);
}

void TestGuiWorkflows::testViceDialogModesColorPreservationPresetsAndCreateNew()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setLastViceSnapshotPath(QString());

    MainWindow* const win = MainWindow::getInstance();
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());
    const QString demo_vsf = tmp_dir.filePath(QStringLiteral("demo_full.vsf"));
    const QString nospr_vsf = tmp_dir.filePath(QStringLiteral("no_sprites.vsf"));
    const QString bitmap_vsf = tmp_dir.filePath(QStringLiteral("bitmap_mc.vsf"));
    QVERIFY(WriteDemoViceSnapshot(demo_vsf));
    QVERIFY(WriteSyntheticViceSnapshot(nospr_vsf, false, 0x00U));
    QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

    State active_text_state;

    // 1. Q1 / Q2 / Q3 Alignment Defaults & Persistence.
    {
        ImportVICEDialog vdlg(win, &active_text_state, QStringLiteral("commando"), ViceImportLaunchMode::kStandard);
        vdlg.setFilepath(demo_vsf);
        vdlg.show();
        QApplication::processEvents();

        QCOMPARE(vdlg.selectedTarget(), ViceImportTarget::kNewProject);
        const QTabWidget* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->currentIndex(), 0);

        const QCheckBox* const show_sprites_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("showSpritesOverlayCheck"));
        QVERIFY(show_sprites_cb != nullptr);
        QVERIFY(show_sprites_cb->isChecked());

        // Switching to a $D015 == 0 snapshot defaults Show Sprites to unchecked.
        vdlg.setFilepath(nospr_vsf);
        QVERIFY(!show_sprites_cb->isChecked());

        // Reload demo_vsf and accept to persist Q2 last snapshot path.
        vdlg.setFilepath(demo_vsf);
        vdlg.accept();
        QCOMPARE(Preferences::getInstance().getLastViceSnapshotPath(), demo_vsf);
    }

    // Fresh dialog auto-preloads demo_vsf when file exists on disk.
    {
        ImportVICEDialog auto_dlg(win);
        QVERIFY(auto_dlg.previewState() != nullptr);
        QCOMPARE(auto_dlg.getFilepath(), demo_vsf);
    }

    // Deleted last-snapshot file causes no crash and leaves empty/invalid state.
    {
        const QString transient_vsf = tmp_dir.filePath(QStringLiteral("transient.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(transient_vsf, false, 0x00U));
        Preferences::getInstance().setLastViceSnapshotPath(transient_vsf);
        QVERIFY(QFile::remove(transient_vsf));

        ImportVICEDialog missing_dlg(win);
        QVERIFY(missing_dlg.previewState() == nullptr);
        QVERIFY(missing_dlg.getFilepath().isEmpty());
        const QPushButton* const import_btn = missing_dlg.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(import_btn != nullptr);
        QVERIFY(!import_btn->isEnabled());
    }
    Preferences::getInstance().setLastViceSnapshotPath(QString());

    // 2. D5 Color Override Preservation (FG Global toggle + swatch override + Reset Colors).
    {
        ImportVICEDialog vdlg(win, &active_text_state, QStringLiteral("commando"), ViceImportLaunchMode::kStandard);
        vdlg.setFilepath(demo_vsf);
        vdlg.show();
        QApplication::processEvents();

        QComboBox* const fg_combo = vdlg.findChild<QComboBox*>(QStringLiteral("fgModeCombo"));
        QVERIFY(fg_combo != nullptr);
        fg_combo->setCurrentIndex(2); // Global
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 1);

        fg_combo->setCurrentIndex(0); // Back to One Per Char
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 1);

        // Override BG ($D021) swatch to color 2 (Red), scrub charset addr by +2048,
        // confirm override persists, then click Reset Colors to restore $D021 = 6.
        ColorRectWidget* const bg_swatch = vdlg.findChild<ColorRectWidget*>(QStringLiteral("swatchBg"));
        QVERIFY(VerifySwatchOpensSelectColorDialog(bg_swatch, 2));
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 2);

        QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QVERIFY(cs_spin != nullptr);
        cs_spin->setValue(cs_spin->value() + 2048);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 2);

        QPushButton* const reset_colors_btn = vdlg.findChild<QPushButton*>(QStringLiteral("resetColorsButton"));
        QVERIFY(reset_colors_btn != nullptr);
        reset_colors_btn->click();
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
    }

    // 3. Bitmap Mode UI Safety, Tab 1 Bitmap Preview Colors (Landmine #3 & Fellow Adj #3),
    //    and Bitmap Source -> Text Target Merge Guard.
    {
        ImportVICEDialog vdlg(win, &active_text_state, QStringLiteral("text_proj"), ViceImportLaunchMode::kStandard);
        vdlg.setFilepath(bitmap_vsf);
        vdlg.show();
        QApplication::processEvents();

        const QComboBox* const mode_combo = vdlg.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QVERIFY(mode_combo != nullptr);
        QVERIFY(mode_combo->currentIndex() >= 0 && mode_combo->currentIndex() <= 2);
        QVERIFY(vdlg.previewState() != nullptr);
        QVERIFY(vdlg.previewState()->isBitmapMulticolorMode());

        // Verify two Bitmap Multicolor cells with distinct Screen RAM colors render
        // distinct pixels in Tab 1's 16x16 Charset preview (pen 01 = Screen RAM hi nibble).
        const ViceViewportCanvas* const cs_preview = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("charsetPreview"));
        QVERIFY(cs_preview != nullptr);
        const QImage cs_img = cs_preview->renderedCharsetImage();
        QCOMPARE(cs_img.size(), QSize(128, 128));
        const QRgb cell0_px = cs_img.pixel(2, 2);
        const QRgb cell1_px = cs_img.pixel(10, 2);
        QCOMPARE(cell0_px, Palette::getColor(2).rgba());
        QCOMPARE(cell1_px, Palette::getColor(5).rgba());
        QVERIFY(cell0_px != cell1_px);

        // Switch target to Current Project (Text) -> Charset and Map disabled, Sprites enabled.
        QRadioButton* const current_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QVERIFY(current_radio != nullptr);
        current_radio->setChecked(true);
        const QCheckBox* const cs_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        const QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        const QCheckBox* const spr_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        QVERIFY(cs_cb != nullptr && map_cb != nullptr && spr_cb != nullptr);
        QVERIFY(!cs_cb->isEnabled());
        QVERIFY(!map_cb->isEnabled());
        QVERIFY(spr_cb->isEnabled());
    }

    // 4. Tab 3 Scrollable Sprite Grid (1..256), QListView::Static, & Mask Persistence.
    {
        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(demo_vsf);
        vdlg.show();
        QApplication::processEvents();

        QTabWidget* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        QRadioButton* const ram_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteSourceRamRadio"));
        QSpinBox* const count_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteCountSpin"));
        QListWidget* const list_widget = vdlg.findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
        QPushButton* const clear_btn = vdlg.findChild<QPushButton*>(QStringLiteral("clearSpritesButton"));
        QPushButton* const all_btn = vdlg.findChild<QPushButton*>(QStringLiteral("selectAllSpritesButton"));
        QPushButton* const nonempty_btn = vdlg.findChild<QPushButton*>(QStringLiteral("selectNonEmptySpritesButton"));
        QCheckBox* const grid_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("displayGridCheck"));
        QVERIFY(tabs && ram_radio && count_spin && list_widget && clear_btn && all_btn && nonempty_btn && grid_cb);

        tabs->setCurrentIndex(3);
        ram_radio->setChecked(true);
        count_spin->setValue(64);
        QCOMPARE(list_widget->count(), 64);
        QCOMPARE(list_widget->movement(), QListView::Static);

        auto count_checked = [list_widget]() {
            int checked = 0;
            for (int r = 0; r < list_widget->count(); ++r) {
                if (list_widget->item(r)->checkState() == Qt::Checked) {
                    ++checked;
                }
            }
            return checked;
        };

        clear_btn->click();
        QCOMPARE(count_checked(), 0);
        all_btn->click();
        QCOMPARE(count_checked(), 64);
        nonempty_btn->click();
        // demo_vsf places 4 non-empty sprites at $3000..$30FF and zeros afterwards.
        QCOMPARE(count_checked(), 4);

        // Manually uncheck item 0, switch to Tab 1, toggle Grid AND scrub Screen RAM
        // (RAM Bank sprites do not depend on Screen RAM) -> item 0 remains unchecked.
        list_widget->item(0)->setCheckState(Qt::Unchecked);
        QCOMPARE(list_widget->item(0)->checkState(), Qt::Unchecked);
        tabs->setCurrentIndex(0);
        grid_cb->setChecked(true);
        QSpinBox* const sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QVERIFY(sr_spin != nullptr);
        sr_spin->setValue(sr_spin->value() + 1024);
        tabs->setCurrentIndex(3);
        QCOMPARE(list_widget->item(0)->checkState(), Qt::Unchecked);

        // Regression: unchecking Allow unaligned resets both step combos & spinboxes to 2048 / 1024.
        tabs->setCurrentIndex(0);
        QComboBox* const cs_step = vdlg.findChild<QComboBox*>(QStringLiteral("charsetStepCombo"));
        QComboBox* const sr_step = vdlg.findChild<QComboBox*>(QStringLiteral("screenStepCombo"));
        QCheckBox* const unaligned_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QVERIFY(cs_step && sr_step && unaligned_cb && cs_spin);
        cs_step->setCurrentIndex(3); // 8 B ($08) -> auto-checks Allow unaligned
        sr_step->setCurrentIndex(3); // 8 B ($08)
        QVERIFY(unaligned_cb->isChecked());
        QCOMPARE(cs_spin->singleStep(), 8);
        QCOMPARE(sr_spin->singleStep(), 8);
        unaligned_cb->setChecked(false);
        QCOMPARE(cs_step->currentIndex(), 0);
        QCOMPARE(sr_step->currentIndex(), 0);
        QCOMPARE(cs_spin->singleStep(), 2048);
        QCOMPARE(sr_spin->singleStep(), 1024);
    }

    // 4b. Regression (Finding #1): 0 selected sprites with Sprites (Replace) + Charset
    //     in Current Project mode must set mergeSelection().importSprites == false
    //     so existing project sprites are never silently wiped, and accept() rejects
    //     when no valid asset is selected.
    {
        ImportVICEDialog vdlg(win, &active_text_state, QStringLiteral("commando"), ViceImportLaunchMode::kStandard);
        vdlg.setFilepath(demo_vsf);
        QRadioButton* const current_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QCheckBox* const cs_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const vic_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        QCheckBox* const spr_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        QRadioButton* const replace_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteReplaceRadio"));
        QPushButton* const clear_btn = vdlg.findChild<QPushButton*>(QStringLiteral("clearSpritesButton"));
        QPushButton* const import_btn = vdlg.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(current_radio && cs_cb && map_cb && vic_cb && spr_cb && replace_radio && clear_btn && import_btn);

        current_radio->setChecked(true);
        spr_cb->setChecked(true);
        replace_radio->setChecked(true);
        clear_btn->click(); // 0 sprites selected

        // With all other assets unchecked and 0 sprites selected, Import is disabled and accept() is ignored.
        cs_cb->setChecked(false);
        map_cb->setChecked(false);
        vic_cb->setChecked(false);
        QVERIFY(!import_btn->isEnabled());
        vdlg.accept();
        QVERIFY(vdlg.result() != QDialog::Accepted);

        // Checking Charset enables Import; accepting must NOT set importSprites=true.
        cs_cb->setChecked(true);
        QVERIFY(import_btn->isEnabled());
        vdlg.accept();
        QCOMPARE(vdlg.result(), static_cast<int>(QDialog::Accepted));
        const vchar64::ViceMergeSelection sel = vdlg.mergeSelection();
        QVERIFY(sel.importCharset);
        QVERIFY(!sel.importSprites);
        QVERIFY(!sel.importEntities);
    }

    // 5. Create New Project Finalization & takeImportedState() Ownership.
    {
        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(demo_vsf);
        QTabWidget* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        QListWidget* const list_widget = vdlg.findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
        QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const ent_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerEntitiesCheck"));
        QVERIFY(tabs && list_widget && map_cb && ent_cb);

        // Open Tab 4 to cherry-pick sprites #0 + #1 (paired hero), unchecking #2 and #3.
        tabs->setCurrentIndex(3);
        QCOMPARE(list_widget->count(), 4);
        list_widget->item(2)->setCheckState(Qt::Unchecked);
        list_widget->item(3)->setCheckState(Qt::Unchecked);
        map_cb->setChecked(false);
        ent_cb->setChecked(true);

        vdlg.accept();
        std::unique_ptr<State> out = vdlg.takeImportedState();
        QVERIFY(out != nullptr);
        QVERIFY(vdlg.takeImportedState() == nullptr);
        QCOMPARE(out->spriteBank().sprites.size(), size_t { 2U });
        QCOMPARE(out->spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
        QCOMPARE(out->getMapSize(), QSize(40, 25));
        for (const uint16_t cell : out->map()) {
            QCOMPARE(cell, uint16_t { 0x20U });
        }
        // Unchecked-Map replaceMap() ran BEFORE re-applying filtered entities.
        QCOMPARE(out->entityLayer().entities.size(), size_t { 1U });
    }

    // Unchecked Charset/Bitmap in Bitmap Picture Rip mode disables Map (40x25),
    // updates Action Plan & Import button cleanly, and returns a clean Text-mode State.
    {
        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(bitmap_vsf);
        QCheckBox* const cs_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const vic_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        const QLabel* const plan_label = vdlg.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        const QPushButton* const import_btn = vdlg.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(cs_cb && map_cb && vic_cb && plan_label && import_btn);

        QVERIFY(cs_cb->isChecked());
        QVERIFY(map_cb->isEnabled());
        QVERIFY(map_cb->isChecked());

        // Unchecking Bitmap disables Map and removes it from the Action Plan.
        cs_cb->setChecked(false);
        QVERIFY(!map_cb->isEnabled());
        QVERIFY(!plan_label->text().contains(QStringLiteral("Map")));
        QVERIFY(import_btn->isEnabled()); // VIC Colors is still checked.

        // Unchecking VIC Colors leaves no enabled asset -> Import disables.
        vic_cb->setChecked(false);
        QVERIFY(!import_btn->isEnabled());
        QVERIFY(plan_label->text().contains(QStringLiteral("Select at least one")));

        // Re-checking Bitmap re-enables Map and Import cleanly.
        cs_cb->setChecked(true);
        QVERIFY(map_cb->isEnabled());
        QVERIFY(map_cb->isChecked());
        QVERIFY(import_btn->isEnabled());

        // Uncheck Bitmap again with VIC Colors checked -> creates clean Text-mode State.
        cs_cb->setChecked(false);
        vic_cb->setChecked(true);
        QVERIFY(!map_cb->isEnabled());
        QVERIFY(import_btn->isEnabled());

        vdlg.accept();
        std::unique_ptr<State> out = vdlg.takeImportedState();
        QVERIFY(out != nullptr);
        QVERIFY(!out->isBitmapMode());
        QCOMPARE(out->charset().size(), size_t { 2048U });
    }

    // 6. Saved VICE Rip Presets Backwards Compatibility (16 legacy keys + autoPairOverlays default).
    {
        const QString legacy_name = QStringLiteral("TestLegacyPreset_M3");
        const QString saved_name = QStringLiteral("TestSavedPreset_M3");
        prefs_guard.trackPreset(legacy_name);
        prefs_guard.trackPreset(saved_name);

        QJsonObject legacy_obj;
        legacy_obj.insert(QStringLiteral("charsetAddr"), 0x1235);
        legacy_obj.insert(QStringLiteral("screenAddr"), 0x0503);
        legacy_obj.insert(QStringLiteral("charMode"), 1);
        legacy_obj.insert(QStringLiteral("fgMode"), 2);
        legacy_obj.insert(QStringLiteral("pictureRip"), false);
        legacy_obj.insert(QStringLiteral("colorAddr"), 0x9001);
        legacy_obj.insert(QStringLiteral("useTileTable"), true);
        legacy_obj.insert(QStringLiteral("tileTableAddr"), 0x3123);
        legacy_obj.insert(QStringLiteral("tileW"), 2);
        legacy_obj.insert(QStringLiteral("tileH"), 2);
        legacy_obj.insert(QStringLiteral("tileCount"), 32);
        legacy_obj.insert(QStringLiteral("spriteMode"), 0);
        legacy_obj.insert(QStringLiteral("spriteBankAddr"), 0x3000);
        legacy_obj.insert(QStringLiteral("spriteCount"), 16);
        legacy_obj.insert(QStringLiteral("spriteMulticolor"), true);
        legacy_obj.insert(QStringLiteral("spriteEntities"), false);
        Preferences::getInstance().saveViceRipPreset(
            legacy_name,
            QJsonDocument(legacy_obj).toJson(QJsonDocument::Compact));

        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(demo_vsf);
        QComboBox* const preset_combo = vdlg.findChild<QComboBox*>(QStringLiteral("presetCombo"));
        QPushButton* const load_btn = vdlg.findChild<QPushButton*>(QStringLiteral("loadPresetButton"));
        QPushButton* const save_btn = vdlg.findChild<QPushButton*>(QStringLiteral("savePresetButton"));
        QVERIFY(preset_combo && load_btn && save_btn);

        const int legacy_idx = preset_combo->findText(legacy_name);
        QVERIFY(legacy_idx >= 0);
        preset_combo->setCurrentIndex(legacy_idx);
        load_btn->click();

        const QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        const QSpinBox* const sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        const QRadioButton* const tile_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        const QCheckBox* const spr_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        const QCheckBox* const pair_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("autoPairOverlaysCheck"));
        QVERIFY(cs_spin && sr_spin && tile_radio && spr_cb && pair_cb);

        QCOMPARE(cs_spin->value(), 0x1235);
        QCOMPARE(sr_spin->value(), 0x0503);
        QVERIFY(tile_radio->isChecked());
        QVERIFY(!spr_cb->isChecked());
        QVERIFY(pair_cb->isChecked());

        // Save preset while footer Sprites is unchecked and verify spriteMode == 0 + all 16 legacy keys.
        QTimer::singleShot(0, [&saved_name]() {
            auto* const input_dlg = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            if (input_dlg != nullptr) {
                input_dlg->setTextValue(saved_name);
                input_dlg->accept();
            }
        });
        save_btn->click();
        QApplication::processEvents();

        const QByteArray saved_bytes = Preferences::getInstance().getViceRipPreset(saved_name);
        QVERIFY(!saved_bytes.isEmpty());
        const QJsonObject saved_obj = QJsonDocument::fromJson(saved_bytes).object();
        const std::array<const char*, 16> kLegacyKeys {
            "charsetAddr",
            "screenAddr",
            "charMode",
            "fgMode",
            "pictureRip",
            "colorAddr",
            "useTileTable",
            "tileTableAddr",
            "tileW",
            "tileH",
            "tileCount",
            "spriteMode",
            "spriteBankAddr",
            "spriteCount",
            "spriteMulticolor",
            "spriteEntities",
        };
        for (const char* const key : kLegacyKeys) {
            QVERIFY2(saved_obj.contains(QLatin1String(key)), key);
        }
        QCOMPARE(saved_obj.value(QStringLiteral("spriteMode")).toInt(-1), 0);
        QCOMPARE(saved_obj.value(QStringLiteral("charsetAddr")).toInt(-1), 0x1235);
        QCOMPARE(saved_obj.value(QStringLiteral("screenAddr")).toInt(-1), 0x0503);

        // Regression (Finding #4): loading a VIC-aligned preset leaves Allow unaligned unchecked.
        const QString aligned_name = QStringLiteral("TestAlignedPreset_M3");
        prefs_guard.trackPreset(aligned_name);
        QJsonObject aligned_obj = legacy_obj;
        aligned_obj.insert(QStringLiteral("charsetAddr"), 0x2000);
        aligned_obj.insert(QStringLiteral("screenAddr"), 0x0400);
        Preferences::getInstance().saveViceRipPreset(
            aligned_name,
            QJsonDocument(aligned_obj).toJson(QJsonDocument::Compact));

        ImportVICEDialog aligned_dlg(win);
        aligned_dlg.setFilepath(demo_vsf);
        QComboBox* const aligned_combo = aligned_dlg.findChild<QComboBox*>(QStringLiteral("presetCombo"));
        QPushButton* const aligned_load_btn = aligned_dlg.findChild<QPushButton*>(QStringLiteral("loadPresetButton"));
        const QCheckBox* const aligned_unaligned_cb = aligned_dlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QVERIFY(aligned_combo && aligned_load_btn && aligned_unaligned_cb);
        const int aligned_idx = aligned_combo->findText(aligned_name);
        QVERIFY(aligned_idx >= 0);
        aligned_combo->setCurrentIndex(aligned_idx);
        aligned_load_btn->click();
        QVERIFY(!aligned_unaligned_cb->isChecked());
    }

    // 7. Regression (Phase 4 Finding 1): Tab 2 _bitmapAddrSpin / _bitmapScreenAddrSpin
    //    maxima stay synced with Tab 1 across init, VIC defaults, presets, Allow unaligned
    //    toggles, arrow stepping, and wheel scrubbing (no upper-bound desync).
    {
        ImportVICEDialog vdlg(win);
        QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSlider* const cs_slider = vdlg.findChild<QSlider*>(QStringLiteral("charsetSlider"));
        QSpinBox* const sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QSlider* const sr_slider = vdlg.findChild<QSlider*>(QStringLiteral("screenSlider"));
        QSpinBox* const bm_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QSpinBox* const bm_sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("bitmapScreenAddrSpin"));
        QCheckBox* const unaligned_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QTabWidget* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        ViceViewportCanvas* const tab2_preview
            = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab2Preview"));
        QVERIFY(cs_spin && cs_slider && sr_spin && sr_slider && bm_spin && bm_sr_spin
            && unaligned_cb && tabs && tab2_preview);

        // Constructor / buildTab2TilesAndBitmap() initializes aligned maxima.
        QCOMPARE(bm_spin->maximum(), 0xF800);
        QCOMPARE(bm_sr_spin->maximum(), 0xFC00);

        vdlg.setFilepath(bitmap_vsf);
        vdlg.show();
        QApplication::processEvents();
        QVERIFY(!unaligned_cb->isChecked());
        QCOMPARE(bm_spin->maximum(), 0xF800);
        QCOMPARE(bm_sr_spin->maximum(), 0xFC00);

        // Switch to Tab 2 and test upper-bound stepUp() + wheel scrub while aligned.
        tabs->setCurrentIndex(1);
        QApplication::processEvents();
        cs_spin->setValue(0xF800);
        sr_spin->setValue(0xFC00);
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(bm_sr_spin->value(), 0xFC00);

        bm_spin->stepUp();
        bm_sr_spin->stepUp();
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(cs_spin->value(), 0xF800);
        QCOMPARE(cs_slider->value(), 0xF800);
        QCOMPARE(bm_sr_spin->value(), 0xFC00);
        QCOMPARE(sr_spin->value(), 0xFC00);
        QCOMPARE(sr_slider->value(), 0xFC00);
        QVERIFY(vdlg.previewState() != nullptr);
        QCOMPARE(vdlg.previewState()->charset()[0], uint8_t { 0xAAU });
        QCOMPARE(vdlg.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        auto send_tab2_wheel = [tab2_preview](int delta_y, Qt::KeyboardModifiers mods) {
            const QPointF center(
                static_cast<double>(tab2_preview->width()) * 0.5,
                static_cast<double>(tab2_preview->height()) * 0.5);
            QWheelEvent ev(
                center,
                tab2_preview->mapToGlobal(center),
                QPoint(0, 0),
                QPoint(0, delta_y),
                Qt::NoButton,
                mods,
                Qt::NoScrollPhase,
                false);
            QApplication::sendEvent(tab2_preview, &ev);
        };

        // Plain wheel pans ViceViewportCanvas without scrubbing bitmap/charset addresses.
        tab2_preview->setZoomFactor(2.0, std::nullopt);
        const QPointF cam_before_plain_wheel = tab2_preview->cameraState().viewCenter;
        send_tab2_wheel(120, Qt::NoModifier);
        QVERIFY(tab2_preview->cameraState().viewCenter != cam_before_plain_wheel);
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(cs_spin->value(), 0xF800);

        // Alt+wheel scrubs RAM address and clamps cleanly at aligned upper bound $F800.
        send_tab2_wheel(120, Qt::AltModifier);
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(cs_spin->value(), 0xF800);
        QCOMPARE(cs_slider->value(), 0xF800);
        QCOMPARE(vdlg.previewState()->charset()[0], uint8_t { 0xAAU });
        QCOMPARE(vdlg.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        // Alt+wheel scrubbing up from $E000 clamps cleanly to $F800 across both spinboxes.
        cs_spin->setValue(0xE000);
        QCOMPARE(bm_spin->value(), 0xE000);
        send_tab2_wheel(120, Qt::AltModifier);
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(cs_spin->value(), 0xF800);
        QCOMPARE(cs_slider->value(), 0xF800);
        QCOMPARE(vdlg.previewState()->charset()[0], uint8_t { 0xAAU });
        QCOMPARE(vdlg.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        // Checking Allow unaligned unlocks $FFFF on Tab 2 spinboxes; unchecking re-clamps cleanly.
        unaligned_cb->setChecked(true);
        QCOMPARE(bm_spin->maximum(), 0xFFFF);
        QCOMPARE(bm_sr_spin->maximum(), 0xFFFF);
        bm_spin->setValue(0xFFFF);
        bm_sr_spin->setValue(0xFFFF);
        QCOMPARE(cs_spin->value(), 0xFFFF);
        QCOMPARE(sr_spin->value(), 0xFFFF);

        unaligned_cb->setChecked(false);
        QCOMPARE(bm_spin->maximum(), 0xF800);
        QCOMPARE(bm_sr_spin->maximum(), 0xFC00);
        QCOMPARE(bm_spin->value(), 0xF800);
        QCOMPARE(cs_spin->value(), 0xF800);
        QCOMPARE(cs_slider->value(), 0xF800);
        QCOMPARE(bm_sr_spin->value(), 0xFC00);
        QCOMPARE(sr_spin->value(), 0xFC00);
        QCOMPARE(sr_slider->value(), 0xFC00);

        // applyPresetObject() updates Tab 2 maxima for both unaligned and aligned presets.
        const QString high_preset_name = QStringLiteral("TestBitmapMaxUnaligned_R1");
        const QString aligned_preset_name = QStringLiteral("TestBitmapMaxAligned_R1");
        prefs_guard.trackPreset(high_preset_name);
        prefs_guard.trackPreset(aligned_preset_name);

        QJsonObject high_obj;
        high_obj.insert(QStringLiteral("charsetAddr"), 0xFF00);
        high_obj.insert(QStringLiteral("screenAddr"), 0xFE00);
        high_obj.insert(QStringLiteral("pictureRip"), true);
        Preferences::getInstance().saveViceRipPreset(
            high_preset_name,
            QJsonDocument(high_obj).toJson(QJsonDocument::Compact));

        QJsonObject aligned_obj;
        aligned_obj.insert(QStringLiteral("charsetAddr"), 0x2000);
        aligned_obj.insert(QStringLiteral("screenAddr"), 0x0400);
        aligned_obj.insert(QStringLiteral("pictureRip"), true);
        Preferences::getInstance().saveViceRipPreset(
            aligned_preset_name,
            QJsonDocument(aligned_obj).toJson(QJsonDocument::Compact));

        ImportVICEDialog preset_dlg(win);
        preset_dlg.setFilepath(bitmap_vsf);
        QComboBox* const p_combo = preset_dlg.findChild<QComboBox*>(QStringLiteral("presetCombo"));
        QPushButton* const p_load = preset_dlg.findChild<QPushButton*>(QStringLiteral("loadPresetButton"));
        QPushButton* const p_reset = preset_dlg.findChild<QPushButton*>(QStringLiteral("resetVicButton"));
        QSpinBox* const p_bm = preset_dlg.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QSpinBox* const p_bm_sr = preset_dlg.findChild<QSpinBox*>(QStringLiteral("bitmapScreenAddrSpin"));
        QCheckBox* const p_unaligned = preset_dlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QVERIFY(p_combo && p_load && p_reset && p_bm && p_bm_sr && p_unaligned);

        const int high_idx = p_combo->findText(high_preset_name);
        QVERIFY(high_idx >= 0);
        p_combo->setCurrentIndex(high_idx);
        p_load->click();
        QVERIFY(p_unaligned->isChecked());
        QCOMPARE(p_bm->maximum(), 0xFFFF);
        QCOMPARE(p_bm_sr->maximum(), 0xFFFF);
        QCOMPARE(p_bm->value(), 0xFF00);
        QCOMPARE(p_bm_sr->value(), 0xFE00);

        const int aligned_idx = p_combo->findText(aligned_preset_name);
        QVERIFY(aligned_idx >= 0);
        p_combo->setCurrentIndex(aligned_idx);
        p_load->click();
        QVERIFY(!p_unaligned->isChecked());
        QCOMPARE(p_bm->maximum(), 0xF800);
        QCOMPARE(p_bm_sr->maximum(), 0xFC00);
        QCOMPARE(p_bm->value(), 0x2000);
        QCOMPARE(p_bm_sr->value(), 0x0400);

        // Reset to VIC-II restores aligned maxima after unaligned editing.
        p_unaligned->setChecked(true);
        QCOMPARE(p_bm->maximum(), 0xFFFF);
        p_reset->click();
        QVERIFY(!p_unaligned->isChecked());
        QCOMPARE(p_bm->maximum(), 0xF800);
        QCOMPARE(p_bm_sr->maximum(), 0xFC00);
    }

    // 8. Regression (Phase 4 Finding 3): SEUCK snapshot seeds Tab 3 RAM Bank address
    //    using Screen RAM's VIC bank ($EC00 & $C000 == $C000) rather than CIA2 bank 0.
    {
        const QString seuck_vsf = tmp_dir.filePath(QStringLiteral("seuck_bank3.vsf"));
        QVERIFY(WriteSyntheticSeuckViceSnapshot(seuck_vsf, 0x80U));

        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(seuck_vsf);
        const QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        const QSpinBox* const sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        const QSpinBox* const spr_bank_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteBankAddrSpin"));
        QVERIFY(cs_spin && sr_spin && spr_bank_spin);
        QCOMPARE(cs_spin->value(), 0xF800);
        QCOMPARE(sr_spin->value(), 0xEC00);
        QCOMPARE(spr_bank_spin->value(), 0xE000);
    }

    // 9. Regression (Phase 4 Finding 4): Unchecking footer Sprites clears previewState()
    //    entity data immediately and keeps it cleared across subsequent preview rebuilds.
    {
        ImportVICEDialog vdlg(win);
        vdlg.setFilepath(demo_vsf);
        QCheckBox* const spr_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        QCheckBox* const ent_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerEntitiesCheck"));
        QSpinBox* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QVERIFY(spr_cb && ent_cb && cs_spin && vdlg.previewState() != nullptr);

        QVERIFY(spr_cb->isChecked());
        QVERIFY(ent_cb->isEnabled());
        ent_cb->setChecked(true);
        QVERIFY(!vdlg.previewState()->entityTypes().empty());
        QVERIFY(!vdlg.previewState()->entityLayer().entities.empty());

        // Unchecking Sprites disables Entities in place and clears previewState() entities.
        spr_cb->setChecked(false);
        QVERIFY(!ent_cb->isEnabled());
        QVERIFY(ent_cb->isChecked());
        QVERIFY(vdlg.previewState()->entityTypes().empty());
        QVERIFY(vdlg.previewState()->entityLayer().entities.empty());

        // Scrubbing an address triggers rebuildPreviewFromConfig() and must keep entities empty.
        cs_spin->setValue(cs_spin->value() + 2048);
        QVERIFY(vdlg.previewState()->entityTypes().empty());
        QVERIFY(vdlg.previewState()->entityLayer().entities.empty());

        // Toggling Entities programmatically while Sprites is unchecked must also keep entities empty.
        ent_cb->setChecked(false);
        ent_cb->setChecked(true);
        QVERIFY(vdlg.previewState()->entityTypes().empty());
        QVERIFY(vdlg.previewState()->entityLayer().entities.empty());

        // Re-checking Sprites re-enables Entities and restores previewState() entity data.
        spr_cb->setChecked(true);
        QVERIFY(ent_cb->isEnabled());
        QVERIFY(!vdlg.previewState()->entityTypes().empty());
        QVERIFY(!vdlg.previewState()->entityLayer().entities.empty());
    }

    // 10. Regression (Ponytail #2 & #3): Full 256-sprite bank Append disables Import
    //     in Standard Merge mode, and constructor preselected_path bypasses saved lastViceSnapshotPath.
    {
        State full_bank_state;
        vchar64::SpriteBank bank_256;
        bank_256.sprites.resize(vchar64::SpriteBank::kMaxSprites);
        full_bank_state.setSpriteBankDirect(bank_256);

        // Save bitmap_vsf as lastViceSnapshotPath, then construct with explicit demo_vsf:
        // constructor must load demo_vsf directly without falling back to bitmap_vsf.
        Preferences::getInstance().setLastViceSnapshotPath(bitmap_vsf);
        ImportVICEDialog vdlg(
            win,
            &full_bank_state,
            QStringLiteral("full_bank"),
            ViceImportLaunchMode::kStandard,
            nullptr,
            demo_vsf);
        QCOMPARE(vdlg.getFilepath(), demo_vsf);
        QVERIFY(vdlg.previewState() != nullptr);
        QVERIFY(!vdlg.previewState()->isBitmapMode());
        QCOMPARE(vdlg.previewState()->spriteBank().sprites.size(), size_t { 4U });

        QRadioButton* const current_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QCheckBox* const cs_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const vic_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        QCheckBox* const spr_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        QRadioButton* const append_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteAppendRadio"));
        QRadioButton* const replace_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteReplaceRadio"));
        const QLabel* const plan_label = vdlg.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        const QPushButton* const import_btn = vdlg.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(current_radio && cs_cb && map_cb && vic_cb && spr_cb && append_radio && replace_radio && plan_label && import_btn);

        current_radio->setChecked(true);
        cs_cb->setChecked(false);
        map_cb->setChecked(false);
        vic_cb->setChecked(false);
        spr_cb->setChecked(true);
        append_radio->setChecked(true);

        QVERIFY(!import_btn->isEnabled());
        QVERIFY2(plan_label->text().contains(QStringLiteral("full"), Qt::CaseInsensitive), qPrintable(plan_label->text()));
        QVERIFY(!plan_label->text().contains(QStringLiteral("append 0 sprites")));
        vdlg.accept();
        QVERIFY(vdlg.result() != QDialog::Accepted);

        // Switching to Replace enables Import cleanly on a full 256-sprite bank.
        replace_radio->setChecked(true);
        QVERIFY(import_btn->isEnabled());
        QVERIFY(plan_label->text().contains(QStringLiteral("#0..#3")));

        // Explicit missing preselected_path must NOT fall back to saved lastViceSnapshotPath.
        const QString missing_path = tmp_dir.filePath(QStringLiteral("explicit_missing.vsf"));
        ImportVICEDialog missing_preselected(
            win,
            nullptr,
            QString(),
            ViceImportLaunchMode::kStandard,
            nullptr,
            missing_path);
        QCOMPARE(missing_preselected.getFilepath(), missing_path);
        QVERIFY(missing_preselected.previewState() == nullptr);
        const QLabel* const err_label = missing_preselected.findChild<QLabel*>(QStringLiteral("errorLabel"));
        QVERIFY(err_label != nullptr);
        QVERIFY(!err_label->text().isEmpty());
    }
}

void TestGuiWorkflows::testSpriteEditorViceImportWorkflowAndPlaceholderSync()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setLastViceSnapshotPath(QString());

    MainWindow* const win = MainWindow::getInstance();
    QTemporaryDir tmp_dir;
    QVERIFY(tmp_dir.isValid());
    const QString vsf_path = tmp_dir.filePath(QStringLiteral("sprite_editor_import.vsf"));
    QVERIFY(WriteDemoViceSnapshot(vsf_path));

    // Pre-seed Q2 last snapshot path so kSpritesOnly auto-preloads it without Browse.
    Preferences::getInstance().setLastViceSnapshotPath(vsf_path);

    // 1. Empty project bank (_hasUntouchedPlaceholder == true):
    //    replaces placeholder at #0, syncs $D025/$D026, and undoes cleanly in 1 step.
    {
        State empty_state;
        QVERIFY(empty_state.spriteBank().sprites.empty());

        SpriteEditorDialog sdlg(&empty_state, win);
        sdlg.show();
        QApplication::processEvents();

        auto* const sprite_list = sdlg.findChild<QListWidget*>(QStringLiteral("spriteList"));
        auto* const import_vice_btn = sdlg.findChild<QPushButton*>(QStringLiteral("importViceButton"));
        auto* const mc0_combo = sdlg.findChild<QComboBox*>(QStringLiteral("mc0Combo"));
        auto* const mc1_combo = sdlg.findChild<QComboBox*>(QStringLiteral("mc1Combo"));
        QVERIFY(sprite_list && import_vice_btn && mc0_combo && mc1_combo);
        QCOMPARE(sprite_list->count(), 1);
        QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 1U });
        QCOMPARE(sdlg.spriteBank().sprites[0].name, QStringLiteral("Sprite 0"));

        bool modal_checked = false;
        bool preloaded_match = false;
        bool tabs_sprites_only = false;
        bool entities_hidden = false;
        bool shared_colors_default_checked = false;
        bool plan_starts_at_zero = false;

        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const tabs = dlg->findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
            auto* const footer_ent = dlg->findChild<QCheckBox*>(QStringLiteral("footerEntitiesCheck"));
            auto* const tab3_ent = dlg->findChild<QCheckBox*>(QStringLiteral("tab3EntitiesCheck"));
            auto* const shared_cb = dlg->findChild<QCheckBox*>(QStringLiteral("updateSharedSpriteColorsCheck"));
            auto* const list_widget = dlg->findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
            auto* const plan_label = dlg->findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
            auto* const import_btn = dlg->findChild<QPushButton*>(QStringLiteral("importButton"));
            if (!tabs || !footer_ent || !tab3_ent || !shared_cb || !list_widget || !plan_label || !import_btn) {
                dlg->reject();
                return;
            }
            preloaded_match = (dlg->getFilepath() == vsf_path);
            tabs_sprites_only = !tabs->isTabVisible(0)
                && !tabs->isTabVisible(1)
                && !tabs->isTabVisible(2)
                && tabs->isTabVisible(3)
                && (tabs->currentIndex() == 3);
            entities_hidden = !footer_ent->isVisible() && !tab3_ent->isVisible();
            shared_colors_default_checked = shared_cb->isChecked();
            if (list_widget->count() == 4) {
                list_widget->item(2)->setCheckState(Qt::Unchecked);
                list_widget->item(3)->setCheckState(Qt::Unchecked);
            }
            plan_starts_at_zero = plan_label->text().contains(QStringLiteral("#0..#1"));
            modal_checked = import_btn->isEnabled();
            import_btn->click();
        });

        import_vice_btn->click();
        QApplication::processEvents();

        QVERIFY(modal_checked);
        QVERIFY(preloaded_match);
        QVERIFY(tabs_sprites_only);
        QVERIFY(entities_hidden);
        QVERIFY(shared_colors_default_checked);
        QVERIFY(plan_starts_at_zero);

        QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 2U });
        QCOMPARE(sdlg.spriteBank().sprites[0].overlaySpriteIndex, int16_t { 1 });
        QCOMPARE(sdlg.spriteBank().multicolor0, uint8_t { 10U });
        QCOMPARE(sdlg.spriteBank().multicolor1, uint8_t { 9U });
        QCOMPARE(mc0_combo->currentIndex(), 10);
        QCOMPARE(mc1_combo->currentIndex(), 9);
        QCOMPARE(sprite_list->count(), 2);
        QCOMPARE(sprite_list->currentRow(), 0);

        // Committing to State and pressing Undo once reverts back to an empty sprite bank.
        empty_state.setSpriteBank(sdlg.spriteBank());
        QCOMPARE(empty_state.spriteBank().sprites.size(), size_t { 2U });
        empty_state.undo();
        QVERIFY(empty_state.spriteBank().sprites.empty());
    }

    // 2. Touched placeholder (_hasUntouchedPlaceholder cleared after edit/paint):
    //    appends after existing sprite, preserves animations, leaves $D025/$D026
    //    unchecked by default, and updates live overrideSpriteBank count on re-open.
    {
        State touched_state;
        SpriteEditorDialog sdlg(&touched_state, win);
        sdlg.show();
        QApplication::processEvents();

        auto* const sprite_list = sdlg.findChild<QListWidget*>(QStringLiteral("spriteList"));
        auto* const import_vice_btn = sdlg.findChild<QPushButton*>(QStringLiteral("importViceButton"));
        auto* const name_edit = sdlg.findChild<QLineEdit*>(QStringLiteral("spriteNameEdit"));
        auto* const canvas = sdlg.findChild<SpriteCanvasWidget*>(QStringLiteral("spriteCanvas"));
        auto* const anim_list = sdlg.findChild<QListWidget*>(QStringLiteral("animList"));
        QVERIFY(sprite_list && import_vice_btn && name_edit && canvas && anim_list);

        QPushButton* add_anim_btn = nullptr;
        for (QPushButton* const btn : sdlg.findChildren<QPushButton*>()) {
            if (btn->text() == QStringLiteral("Add Anim")) {
                add_anim_btn = btn;
                break;
            }
        }
        QVERIFY(add_anim_btn != nullptr);

        // Edit placeholder name and paint a pixel, plus create an animation.
        name_edit->selectAll();
        QTest::keyClicks(name_edit, QStringLiteral("Custom0"));
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
        add_anim_btn->click();
        QApplication::processEvents();

        QCOMPARE(sdlg.spriteBank().sprites[0].name, QStringLiteral("Custom0"));
        QCOMPARE(sdlg.spriteBank().animations.size(), size_t { 1U });
        QCOMPARE(anim_list->count(), 1);

        bool modal_ok = false;
        bool shared_unchecked_by_default = false;
        bool plan_appends_at_one = false;

        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const shared_cb = dlg->findChild<QCheckBox*>(QStringLiteral("updateSharedSpriteColorsCheck"));
            auto* const append_radio = dlg->findChild<QRadioButton*>(QStringLiteral("spriteAppendRadio"));
            auto* const list_widget = dlg->findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
            auto* const plan_label = dlg->findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
            auto* const import_btn = dlg->findChild<QPushButton*>(QStringLiteral("importButton"));
            if (!shared_cb || !append_radio || !list_widget || !plan_label || !import_btn) {
                dlg->reject();
                return;
            }
            shared_unchecked_by_default = !shared_cb->isChecked();
            append_radio->setChecked(true);
            if (list_widget->count() == 4) {
                list_widget->item(2)->setCheckState(Qt::Unchecked);
                list_widget->item(3)->setCheckState(Qt::Unchecked);
            }
            plan_appends_at_one = plan_label->text().contains(QStringLiteral("#1..#2"));
            modal_ok = import_btn->isEnabled();
            import_btn->click();
        });

        import_vice_btn->click();
        QApplication::processEvents();

        QVERIFY(modal_ok);
        QVERIFY(shared_unchecked_by_default);
        QVERIFY(plan_appends_at_one);
        QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 3U });
        QCOMPARE(sdlg.spriteBank().sprites[0].name, QStringLiteral("Custom0"));
        QCOMPARE(sdlg.spriteBank().sprites[1].overlaySpriteIndex, int16_t { 2 });
        QCOMPARE(sdlg.spriteBank().multicolor0, uint8_t { 11U });
        QCOMPARE(sdlg.spriteBank().multicolor1, uint8_t { 12U });
        QCOMPARE(sdlg.spriteBank().animations.size(), size_t { 1U });
        QCOMPARE(anim_list->count(), 1);
        QCOMPARE(sprite_list->currentRow(), 1);

        // Re-opening Import VICE while still in SpriteEditorDialog passes the live
        // unsaved 3-sprite overrideSpriteBank so base offset advances to #3..#4.
        bool live_offset_at_three = false;
        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const list_widget = dlg->findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
            auto* const plan_label = dlg->findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
            if (list_widget != nullptr && plan_label != nullptr && list_widget->count() == 4) {
                list_widget->item(2)->setCheckState(Qt::Unchecked);
                list_widget->item(3)->setCheckState(Qt::Unchecked);
                live_offset_at_three = plan_label->text().contains(QStringLiteral("#3..#4"));
            }
            dlg->reject();
        });
        import_vice_btn->click();
        QApplication::processEvents();
        QVERIFY(live_offset_at_three);
        QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 3U });
    }

    // 2b. Painting a single pixel on SpriteCanvasWidget alone clears _hasUntouchedPlaceholder.
    {
        State paint_only_state;
        SpriteEditorDialog sdlg(&paint_only_state, win);
        sdlg.show();
        QApplication::processEvents();

        auto* const canvas = sdlg.findChild<SpriteCanvasWidget*>(QStringLiteral("spriteCanvas"));
        auto* const import_vice_btn = sdlg.findChild<QPushButton*>(QStringLiteral("importViceButton"));
        QVERIFY(canvas && import_vice_btn);

        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
        QApplication::processEvents();

        bool plan_appends_after_painted = false;
        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const plan_label = dlg->findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
            if (plan_label != nullptr) {
                plan_appends_after_painted = plan_label->text().contains(QStringLiteral("#1..#4"));
            }
            dlg->reject();
        });
        import_vice_btn->click();
        QApplication::processEvents();
        QVERIFY(plan_appends_after_painted);
    }

    // 3. Replace mode on populated bank with running animation:
    //    clears stale animations, runs refreshAnimList(), stops playback,
    //    unchecks _animPlayBtn, and syncs $D025/$D026 combos.
    {
        State populated_state;
        vchar64::SpriteBank seeded = BuildDemoSpriteBank();
        seeded.multicolor0 = 2U;
        seeded.multicolor1 = 3U;
        populated_state.setSpriteBankDirect(seeded);

        SpriteEditorDialog sdlg(&populated_state, win);
        sdlg.show();
        QApplication::processEvents();

        auto* const sprite_list = sdlg.findChild<QListWidget*>(QStringLiteral("spriteList"));
        auto* const import_vice_btn = sdlg.findChild<QPushButton*>(QStringLiteral("importViceButton"));
        auto* const mc0_combo = sdlg.findChild<QComboBox*>(QStringLiteral("mc0Combo"));
        auto* const mc1_combo = sdlg.findChild<QComboBox*>(QStringLiteral("mc1Combo"));
        auto* const anim_list = sdlg.findChild<QListWidget*>(QStringLiteral("animList"));
        auto* const anim_play_btn = sdlg.findChild<QPushButton*>(QStringLiteral("animPlayButton"));
        QVERIFY(sprite_list && import_vice_btn && mc0_combo && mc1_combo && anim_list && anim_play_btn);

        QCOMPARE(anim_list->count(), 1);
        QCOMPARE(mc0_combo->currentIndex(), 2);
        QCOMPARE(mc1_combo->currentIndex(), 3);

        // Start animation playback before invoking Replace import.
        anim_play_btn->setChecked(true);
        QApplication::processEvents();
        QVERIFY(anim_play_btn->isChecked());
        QCOMPARE(anim_play_btn->text(), QStringLiteral("Stop"));

        bool modal_ok = false;
        bool shared_checked_on_replace = false;
        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const replace_radio = dlg->findChild<QRadioButton*>(QStringLiteral("spriteReplaceRadio"));
            auto* const shared_cb = dlg->findChild<QCheckBox*>(QStringLiteral("updateSharedSpriteColorsCheck"));
            auto* const list_widget = dlg->findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
            auto* const import_btn = dlg->findChild<QPushButton*>(QStringLiteral("importButton"));
            if (!replace_radio || !shared_cb || !list_widget || !import_btn) {
                dlg->reject();
                return;
            }
            replace_radio->setChecked(true);
            shared_checked_on_replace = shared_cb->isChecked();
            if (list_widget->count() == 4) {
                list_widget->item(2)->setCheckState(Qt::Unchecked);
                list_widget->item(3)->setCheckState(Qt::Unchecked);
            }
            modal_ok = import_btn->isEnabled();
            import_btn->click();
        });

        import_vice_btn->click();
        QApplication::processEvents();

        QVERIFY(modal_ok);
        QVERIFY(shared_checked_on_replace);
        QCOMPARE(sdlg.spriteBank().sprites.size(), size_t { 2U });
        QVERIFY(sdlg.spriteBank().animations.empty());
        QCOMPARE(anim_list->count(), 0);
        QVERIFY(!anim_play_btn->isChecked());
        QCOMPARE(anim_play_btn->text(), QStringLiteral("Play"));
        QCOMPARE(sdlg.spriteBank().multicolor0, uint8_t { 10U });
        QCOMPARE(sdlg.spriteBank().multicolor1, uint8_t { 9U });
        QCOMPARE(mc0_combo->currentIndex(), 10);
        QCOMPARE(mc1_combo->currentIndex(), 9);
        QCOMPARE(sprite_list->count(), 2);
        QCOMPARE(sprite_list->currentRow(), 0);
    }

    // 4. Full 256-sprite bank in SpriteEditorDialog (kSpritesOnly):
    //    Append shows "Import 0 Sprites" disabled with a full-bank hint;
    //    switching to Replace enables "Import 4 Sprites".
    {
        State full_state;
        vchar64::SpriteBank full_bank;
        full_bank.sprites.resize(vchar64::SpriteBank::kMaxSprites);
        full_state.setSpriteBankDirect(full_bank);

        SpriteEditorDialog sdlg(&full_state, win);
        sdlg.show();
        QApplication::processEvents();

        auto* const import_vice_btn = sdlg.findChild<QPushButton*>(QStringLiteral("importViceButton"));
        QVERIFY(import_vice_btn != nullptr);

        bool append_disabled_zero = false;
        bool full_bank_hint = false;
        bool replace_enabled_four = false;

        QTimer::singleShot(0, [&]() {
            auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
            if (dlg == nullptr) {
                return;
            }
            auto* const append_radio = dlg->findChild<QRadioButton*>(QStringLiteral("spriteAppendRadio"));
            auto* const replace_radio = dlg->findChild<QRadioButton*>(QStringLiteral("spriteReplaceRadio"));
            auto* const plan_label = dlg->findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
            auto* const import_btn = dlg->findChild<QPushButton*>(QStringLiteral("importButton"));
            if (!append_radio || !replace_radio || !plan_label || !import_btn) {
                dlg->reject();
                return;
            }

            append_radio->setChecked(true);
            append_disabled_zero = !import_btn->isEnabled()
                && (import_btn->text() == QStringLiteral("Import 0 Sprites"));
            full_bank_hint = plan_label->text().contains(QStringLiteral("full"), Qt::CaseInsensitive);

            replace_radio->setChecked(true);
            replace_enabled_four = import_btn->isEnabled()
                && (import_btn->text() == QStringLiteral("Import 4 Sprites"));
            dlg->reject();
        });

        import_vice_btn->click();
        QApplication::processEvents();

        QVERIFY(append_disabled_zero);
        QVERIFY(full_bank_hint);
        QVERIFY(replace_enabled_four);
        QCOMPARE(sdlg.spriteBank().sprites.size(), vchar64::SpriteBank::kMaxSprites);
    }
}

void TestGuiWorkflows::testMainWindowViceIncrementalMergeUndoRedo()
{
    ScopedVicePreferencesGuard prefs_guard;

    MainWindow* const win = MainWindow::getInstance();
    win->resize(1280, 800);
    win->show();
    QApplication::processEvents();

    const QString commando_path = QStringLiteral(SOURCE_DIR "/examples/game_commando_l1.vchar64proj");
    QVERIFY2(QFileInfo::exists(commando_path), qPrintable(commando_path));
    QVERIFY(win->openFile(commando_path));
    QApplication::processEvents();

    ActiveDocumentRelay* const relay = win->findChild<ActiveDocumentRelay*>();
    QVERIFY(relay != nullptr);
    State* const active_state = relay->activeState();
    QVERIFY(active_state != nullptr);
    QCOMPARE(active_state->getMapCount(), 1);
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));
    const size_t initial_sprites = active_state->spriteBank().sprites.size();
    const size_t initial_entities = active_state->entityLayer(0).entities.size();

    QTabBar* doc_tab_bar = nullptr;
    for (QTabBar* const tb : win->findChildren<QTabBar*>()) {
        if (tb->tabsClosable()) {
            doc_tab_bar = tb;
            break;
        }
    }
    QVERIFY(doc_tab_bar != nullptr);
    const int initial_doc_tabs = doc_tab_bar->count();

    QTemporaryDir vsf_tmp;
    QVERIFY(vsf_tmp.isValid());
    const QString vsf_path = vsf_tmp.filePath(QStringLiteral("merge_target.vsf"));
    QVERIFY(WriteDemoViceSnapshot(vsf_path));
    Preferences::getInstance().setLastViceSnapshotPath(vsf_path);

    bool dialog_driven = false;
    QTimer::singleShot(0, [&dialog_driven]() {
        auto* const dlg = qobject_cast<ImportVICEDialog*>(QApplication::activeModalWidget());
        if (dlg == nullptr) {
            return;
        }
        auto* const current_radio = dlg->findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        auto* const cs_cb = dlg->findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        auto* const map_cb = dlg->findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        auto* const add_tab_radio = dlg->findChild<QRadioButton*>(QStringLiteral("mapAddTabRadio"));
        auto* const spr_cb = dlg->findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
        auto* const append_radio = dlg->findChild<QRadioButton*>(QStringLiteral("spriteAppendRadio"));
        auto* const ent_cb = dlg->findChild<QCheckBox*>(QStringLiteral("footerEntitiesCheck"));
        auto* const import_btn = dlg->findChild<QPushButton*>(QStringLiteral("importButton"));
        if (!current_radio || !cs_cb || !map_cb || !add_tab_radio || !spr_cb || !append_radio || !ent_cb || !import_btn) {
            dlg->reject();
            return;
        }
        current_radio->setChecked(true);
        cs_cb->setChecked(false);
        map_cb->setChecked(true);
        add_tab_radio->setChecked(true);
        spr_cb->setChecked(true);
        append_radio->setChecked(true);
        ent_cb->setChecked(true);
        dialog_driven = import_btn->isEnabled();
        import_btn->click();
    });

    QAction* const vice_action = win->findChild<QAction*>(QStringLiteral("actionImportVICESnapshot"));
    QVERIFY(vice_action != nullptr);
    vice_action->trigger();
    QApplication::processEvents();

    QVERIFY(dialog_driven);
    QCOMPARE(relay->activeState(), active_state);
    QCOMPARE(doc_tab_bar->count(), initial_doc_tabs);
    QCOMPARE(active_state->getMapCount(), 2);
    QCOMPARE(active_state->getMapSize(0), QSize(40, 200));
    QCOMPARE(active_state->getMapSize(1), QSize(40, 25));
    QCOMPARE(active_state->spriteBank().sprites.size(), initial_sprites + 4U);
    QCOMPARE(active_state->entityLayer(1).entities.size(), size_t { 3U });

    // Switch between heterogeneous Map 0 (40x200) and Map 1 (40x25) and repaint MapWidget.
    MapWidget* const map_widget = win->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    active_state->setMapIndex(0);
    QApplication::processEvents();
    map_widget->repaint();
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));

    active_state->setMapIndex(1);
    QApplication::processEvents();
    map_widget->repaint();
    QCOMPARE(active_state->getMapSize(), QSize(40, 25));

    // Single undo reverts the entire incremental merge cleanly.
    active_state->undo();
    QApplication::processEvents();
    QCOMPARE(active_state->getMapCount(), 1);
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));
    QCOMPARE(active_state->spriteBank().sprites.size(), initial_sprites);
    QCOMPARE(active_state->entityLayer(0).entities.size(), initial_entities);
}

void TestGuiWorkflows::testViceDialogTab3MapRipperRamboAndFullAssetMerge()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setLastViceSnapshotPath(QString());

    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    // Active 1x1 Formulaic project to verify Tileset + Materials + Map incremental merge.
    State target_state;
    target_state.setCharMaterialDirect(0, 4U);
    target_state.clearUndoStack();
    const State::TileProperties orig_props = target_state.getTileProperties();

    ImportVICEDialog vdlg(
        nullptr,
        &target_state,
        QStringLiteral("target_1x1.vchar64proj"),
        ViceImportLaunchMode::kStandard,
        nullptr,
        rambo_path);
    vdlg.show();
    QApplication::processEvents();

    auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
    auto* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
    auto* const char_mode_combo = vdlg.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
    auto* const tile_table_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
    auto* const tile_addr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
    auto* const tile_w_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
    auto* const tile_h_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
    auto* const tile_n_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
    auto* const tile_layout_combo = vdlg.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
    auto* const mat_check = vdlg.findChild<QCheckBox*>(QStringLiteral("materialsRamCheck"));
    auto* const mat_addr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("materialsRamAddrSpin"));
    auto* const mat_hi_check = vdlg.findChild<QCheckBox*>(QStringLiteral("materialsHighNibbleCheck"));
    auto* const map_custom_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
    auto* const map_addr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
    auto* const map_w_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
    auto* const map_h_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
    auto* const map_layout_combo = vdlg.findChild<QComboBox*>(QStringLiteral("mapLayoutCombo"));
    auto* const scan_maps_btn = vdlg.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
    auto* const cand_list = vdlg.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
    auto* const target_current = vdlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
    auto* const footer_ts = vdlg.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
    auto* const footer_mat = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMaterialsCheck"));
    auto* const footer_map = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
    auto* const import_btn = vdlg.findChild<QPushButton*>(QStringLiteral("importButton"));
    QVERIFY(tabs && cs_spin && char_mode_combo && tile_table_radio && tile_addr_spin
        && tile_w_spin && tile_h_spin && tile_n_spin && tile_layout_combo
        && mat_check && mat_addr_spin && mat_hi_check
        && map_custom_radio && map_addr_spin && map_w_spin && map_h_spin && map_layout_combo
        && scan_maps_btn && cand_list && target_current && footer_ts && footer_mat && footer_map && import_btn);

    // 1. Configure Rambo gameplay charset ($D000), 8x8 Flip-Y tileset ($EF00, N=68), and Materials.
    cs_spin->setValue(0xD000);
    char_mode_combo->setCurrentIndex(1); // Multicolor
    tabs->setCurrentIndex(1);
    tile_table_radio->setChecked(true);
    tile_addr_spin->setValue(0xEF00);
    tile_w_spin->setValue(8);
    tile_h_spin->setValue(8);
    tile_n_spin->setValue(68);
    tile_layout_combo->setCurrentIndex(1); // Interleaved (Flip-Y)
    mat_check->setChecked(true);
    mat_addr_spin->setValue(0xE000);
    mat_hi_check->setChecked(false);

    // 2. Switch to Tab 3 (Map Ripper), scan RAM asynchronously, and activate Rambo's $E000 (16x238) candidate!
    auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
    QVERIFY(sidebar != nullptr);
    tabs->setCurrentIndex(2);
    scan_maps_btn->click();
    QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning() && cand_list->count() > 0, 3000);

    int rambo_cand_row = -1;
    for (int r = 0; r < cand_list->count(); ++r) {
        if (cand_list->item(r)->text() == QStringLiteral("$E000 (16x238)")) {
            rambo_cand_row = r;
            break;
        }
    }
    QVERIFY2(rambo_cand_row >= 0, "Expected $E000 (16x238) thumbnail in Map Candidate strip");

    QListWidgetItem* const rambo_item = cand_list->item(rambo_cand_row);
    emit cand_list->itemClicked(rambo_item);
    QApplication::processEvents();

    QVERIFY(map_custom_radio->isChecked());
    QCOMPARE(map_addr_spin->value(), 0xE000);
    QCOMPARE(map_w_spin->value(), 16);
    QCOMPARE(map_h_spin->value(), 238);
    map_layout_combo->setCurrentIndex(1); // Row-Major (Flip-Y)
    QVERIFY(vdlg.previewState() != nullptr);
    QCOMPARE(vdlg.previewState()->getTileProperties().size, QSize(8, 8));
    QCOMPARE(vdlg.previewState()->getMapSize(), QSize(16, 238));

    // 3. Switch to Current Project merge: Tileset unchecked blocks 8x8 Map on 1x1 project;
    //    checking Tileset unlocks Map cleanly.
    target_current->setChecked(true);
    QVERIFY(footer_ts->isEnabled());
    QVERIFY(footer_ts->isChecked());
    QVERIFY(footer_mat->isEnabled());
    QVERIFY(footer_mat->isChecked());
    QVERIFY(footer_map->isEnabled());

    footer_ts->setChecked(false);
    QVERIFY(!footer_map->isEnabled());

    footer_ts->setChecked(true);
    QVERIFY(footer_map->isEnabled());
    QVERIFY(import_btn->isEnabled());

    // 4. Accept and execute atomic merge into 1x1 target_state + verify 1-step Undo.
    vdlg.accept();
    QCOMPARE(vdlg.selectedTarget(), ViceImportTarget::kCurrentProject);
    const vchar64::ViceMergePayload payload = vdlg.takeMergePayload();
    const vchar64::ViceMergeSelection sel = vdlg.mergeSelection();
    QVERIFY(sel.importCharset);
    QVERIFY(sel.importTileset);
    QVERIFY(sel.importMaterials);
    QVERIFY(sel.importMap);
    QCOMPARE(payload.tileProperties.size, QSize(8, 8));
    QCOMPARE(payload.tileTable.size(), size_t { 68U * 64U });
    QCOMPARE(payload.mapSize, QSize(16, 238));

    const vchar64::Result<vchar64::ImportReport> merge_res
        = vchar64::ApplyViceMergeToState(target_state, payload, sel);
    QVERIFY2(merge_res.isOk(), qPrintable(merge_res.errorMessage()));
    QCOMPARE(target_state.undoStack()->count(), 1);
    QCOMPARE(target_state.getTileProperties().size, QSize(8, 8));
    QCOMPARE(target_state.getMapCount(), 2);
    QCOMPARE(target_state.getMapSize(1), QSize(16, 238));

    target_state.undo();
    QCOMPARE(target_state.getTileProperties(), orig_props);
    QCOMPARE(target_state.getMapCount(), 1);
    QCOMPARE(target_state.getCharMaterial(0), uint8_t { 4U });
}

void TestGuiWorkflows::testViceStudioWidgetsStandalone()
{
    ScopedVicePreferencesGuard prefs_guard;

    // 1. Preferences persistence for VICE Studio geometry & sidebar visibility.
    {
        Preferences& prefs = Preferences::getInstance();
        const QByteArray sample_geom("vchar64_vice_studio_geom_payload");
        prefs.setViceDialogGeometry(sample_geom);
        QCOMPARE(prefs.getViceDialogGeometry(), sample_geom);

        prefs.setViceSidebarVisible(false);
        QCOMPARE(prefs.getViceSidebarVisible(), false);
        prefs.setViceSidebarVisible(true);
        QCOMPARE(prefs.getViceSidebarVisible(), true);
    }

    // 2. ViceViewportCanvas: Bitmap Multicolor renderedCharsetImage() preserves per-cell colors.
    {
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        banks[0].fill(0U);
        // Bitmap at $2000: cell 0 and cell 1 all 0xFF (pen 11 -> $D800 Color RAM).
        for (size_t row = 0U; row < 8U; ++row) {
            banks[0][0x2000U + row] = 0xFFU;
            banks[0][0x2000U + 8U + row] = 0xFFU;
        }
        banks[0][0x0400U] = 0x13U;
        banks[0][0x0401U] = 0x46U;

        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(1U);
        color_ram[0] = 2U; // Red
        color_ram[1] = 5U; // Green

        std::array<uint8_t, 64> vic_regs { };
        vic_regs[0x11] = 0x3BU; // Bitmap mode
        vic_regs[0x16] = 0x18U; // Multicolor
        vic_regs[0x18] = 0x18U; // Screen $0400, Bitmap $2000
        vic_regs[0x21] = 0U;

        const auto snap_res = vchar64::vice::ViceSnapshot::fromRawMemory(
            std::move(banks),
            color_ram,
            vic_regs,
            0x03U, // VIC Bank 0
            false,
            QStringLiteral("SyntheticBitmapMC"));
        QVERIFY(snap_res.isOk());

        vchar64::vice::ViceRipSession bitmap_session;
        bitmap_session.setSnapshot(snap_res.value());
        bitmap_session.setConfig(vchar64::vice::ViceRipSession::makeDefaultConfig(*snap_res.value()));
        QVERIFY(bitmap_session.syncDirtyStages() != 0U);
        QVERIFY(bitmap_session.previewState() != nullptr);

        ViceViewportCanvas bitmap_canvas;
        bitmap_canvas.setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
        bitmap_canvas.setSource(bitmap_session.previewState(), &bitmap_session.tileAtlasCache());
        bitmap_canvas.resize(256, 256);
        bitmap_canvas.show();
        QApplication::processEvents();

        const QImage charset_img = bitmap_canvas.renderedCharsetImage();
        QCOMPARE(charset_img.size(), QSize(128, 128));
        QCOMPARE(charset_img.pixelColor(0, 0), Palette::getColor(2));
        QCOMPARE(charset_img.pixelColor(8, 0), Palette::getColor(5));
        QVERIFY(!bitmap_canvas.grab().isNull());

        // Bitmap40x25 direct PER_CHAR fallback + CRT preview.
        bitmap_canvas.setViewMode(ViceViewportCanvas::ViewMode::Bitmap40x25);
        bitmap_canvas.setCrtPreviewEnabled(true);
        bitmap_canvas.setGridVisible(true);
        QApplication::processEvents();
        QVERIFY(!bitmap_canvas.grab().isNull());
    }

    // Load real Rambo snapshot for canvas, memory map bar, and discovery sidebar tests.
    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));
    const auto rambo_load = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY2(rambo_load.isOk(), qPrintable(rambo_load.errorMessage()));
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> rambo_snap = rambo_load.value();

    vchar64::vice::ViceRipSession session;
    session.setSnapshot(rambo_snap);
    vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*rambo_snap);
    cfg.charsetOrBitmapAddress = 0xD000U;
    cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
    cfg.useTileTable = true;
    cfg.tileTableAddress = 0xEF00U;
    cfg.tileSize = QSize(8, 8);
    cfg.tileCount = 68;
    cfg.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
    cfg.mapRamAddress = 0xE000;
    cfg.mapSize = QSize(16, 238);
    cfg.mapLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
    session.setConfig(cfg);
    QVERIFY(session.syncDirtyStages() != 0U);
    QVERIFY(session.previewState() != nullptr);

    // 3. ViceViewportCanvas: LIFO Alt+wheel vs plain-wheel pan vs Ctrl+wheel zoom,
    //    rendering modes (CRT, zoomed-out sampler, Tileset grid, Sprite overlay, over-cap),
    //    inspect click/hover, and interactive Crop drag + right-click clear.
    {
        ViceViewportCanvas canvas;
        canvas.setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
        canvas.setSource(session.previewState(), &session.tileAtlasCache());
        canvas.resize(440, 320);
        canvas.show();
        QApplication::processEvents();

        canvas.setZoomFactor(1.0, std::nullopt);
        canvas.setAddressScrubEnabled(true);

        QSignalSpy scrub_spy(&canvas, &ViceViewportCanvas::addressScrubStepped);
        const QPointF center_pos(220.0, 160.0);
        const auto send_wheel = [&](const QPoint& pixel_delta, const QPoint& angle_delta, Qt::KeyboardModifiers mods) {
            QWheelEvent wheel_ev(
                center_pos,
                canvas.mapToGlobal(center_pos),
                pixel_delta,
                angle_delta,
                Qt::NoButton,
                mods,
                Qt::NoScrollPhase,
                false);
            QApplication::sendEvent(&canvas, &wheel_ev);
        };

        // Plain wheel pans without emitting addressScrubStepped.
        const QPointF center_before_pan = canvas.cameraState().viewCenter;
        send_wheel(QPoint(0, 0), QPoint(0, 120), Qt::NoModifier);
        QCOMPARE(scrub_spy.count(), 0);
        QVERIFY(canvas.cameraState().viewCenter != center_before_pan);

        // Ctrl+wheel zooms without emitting addressScrubStepped.
        const qreal zoom_before_ctrl = canvas.zoomFactor();
        send_wheel(QPoint(0, 0), QPoint(0, 120), Qt::ControlModifier);
        QCOMPARE(scrub_spy.count(), 0);
        QVERIFY(canvas.zoomFactor() > zoom_before_ctrl);

        // Alt+wheel accumulates fractional notches and emits addressScrubStepped without panning.
        const QPointF center_before_alt = canvas.cameraState().viewCenter;
        send_wheel(QPoint(0, 0), QPoint(0, 60), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 0);
        send_wheel(QPoint(0, 0), QPoint(0, 60), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 1);
        QCOMPARE(scrub_spy.at(0).at(0).toInt(), 1);
        QCOMPARE(canvas.cameraState().viewCenter, center_before_alt);

        // Alt+wheel macOS horizontal angleDelta.x and pixelDelta.y fallbacks.
        send_wheel(QPoint(0, 0), QPoint(-120, 0), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 2);
        QCOMPARE(scrub_spy.at(1).at(0).toInt(), -1);
        send_wheel(QPoint(0, 120), QPoint(0, 0), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 3);
        QCOMPARE(scrub_spy.at(2).at(0).toInt(), 1);

        // Qt::ScrollEnd resets partial Alt+wheel accumulation so a subsequent +60 does not emit.
        send_wheel(QPoint(0, 0), QPoint(0, 60), Qt::AltModifier);
        QWheelEvent scroll_end_ev(
            center_pos,
            canvas.mapToGlobal(center_pos),
            QPoint(0, 0),
            QPoint(0, 0),
            Qt::NoButton,
            Qt::AltModifier,
            Qt::ScrollEnd,
            false);
        QApplication::sendEvent(&canvas, &scroll_end_ev);
        send_wheel(QPoint(0, 0), QPoint(0, 60), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 3);
        send_wheel(QPoint(0, 0), QPoint(0, 60), Qt::AltModifier);
        QCOMPARE(scrub_spy.count(), 4);
        QCOMPARE(scrub_spy.at(3).at(0).toInt(), 1);

        // Render zoomed-out sampler (tile_px * zoom <= 1.0), CRT under-cap, and CRT over-cap.
        canvas.setZoomFactor(0.01, std::nullopt);
        QVERIFY(!canvas.grab().isNull());
        canvas.setCrtPreviewEnabled(true);
        canvas.setGridVisible(true);
        canvas.setZoomFactor(2.0, std::nullopt);
        QVERIFY(!canvas.grab().isNull());
        canvas.setZoomFactor(0.1, std::nullopt); // Exposed region > 2048 px triggers non-CRT fallback cleanly
        QVERIFY(!canvas.grab().isNull());
        canvas.setCrtPreviewEnabled(false);

        // Inspect hover, leave, and left-click activation on WorldMap.
        canvas.setZoomFactor(0.5, std::nullopt);
        canvas.setCameraState(ViewportCanvas::CameraState { 0.5, QPointF(256.0, 256.0) });
        QApplication::processEvents();

        QSignalSpy hover_spy(&canvas, &ViceViewportCanvas::hoveredCellChanged);
        QSignalSpy click_spy(&canvas, &ViceViewportCanvas::cellActivated);
        const QPointF cell_2_1_pos = canvas.widgetCenterForCell(QPoint(2, 1));
        QMouseEvent hover_ev(
            QEvent::MouseMove,
            cell_2_1_pos,
            canvas.mapToGlobal(cell_2_1_pos),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &hover_ev);
        QVERIFY(hover_spy.count() >= 1);
        QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(2, 1));

        QEvent leave_ev(QEvent::Leave);
        QApplication::sendEvent(&canvas, &leave_ev);
        QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

        QMouseEvent click_ev(
            QEvent::MouseButtonPress,
            cell_2_1_pos,
            canvas.mapToGlobal(cell_2_1_pos),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &click_ev);
        QCOMPARE(click_spy.count(), 1);
        QCOMPARE(click_spy.at(0).at(0).toPoint(), QPoint(2, 1));

        // Interactive Crop drag + right-click clear.
        canvas.setCropModeEnabled(true);
        QSignalSpy crop_spy(&canvas, &ViceViewportCanvas::cropRectChanged);
        const QPointF crop_start_pos = canvas.widgetCenterForCell(QPoint(1, 1));
        const QPointF crop_end_pos = canvas.widgetCenterForCell(QPoint(4, 3));
        QMouseEvent crop_press(
            QEvent::MouseButtonPress,
            crop_start_pos,
            canvas.mapToGlobal(crop_start_pos),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent crop_move(
            QEvent::MouseMove,
            crop_end_pos,
            canvas.mapToGlobal(crop_end_pos),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent crop_release(
            QEvent::MouseButtonRelease,
            crop_end_pos,
            canvas.mapToGlobal(crop_end_pos),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &crop_press);
        QApplication::sendEvent(&canvas, &crop_move);
        QApplication::sendEvent(&canvas, &crop_release);

        QVERIFY(crop_spy.count() >= 2);
        QVERIFY(canvas.cropRect().has_value());
        QCOMPARE(*canvas.cropRect(), QRect(1, 1, 4, 3));
        QVERIFY(!canvas.grab().isNull());

        QMouseEvent clear_crop_ev(
            QEvent::MouseButtonPress,
            crop_start_pos,
            canvas.mapToGlobal(crop_start_pos),
            Qt::RightButton,
            Qt::RightButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &clear_crop_ev);
        QVERIFY(!canvas.cropRect().has_value());

        // Tileset grid (cols = max(1, 32 / 8) = 4) and tile highlight cross-link.
        canvas.setCropModeEnabled(false);
        canvas.setViewMode(ViceViewportCanvas::ViewMode::Tileset);
        QCOMPARE(canvas.gridDimensions().width(), 4);
        QCOMPARE(canvas.gridDimensions().height(), 17);
        canvas.setHighlightedTileIndex(17, true);
        QVERIFY(canvas.highlightedCell().has_value());
        QCOMPARE(*canvas.highlightedCell(), QPoint(1, 4));
        QVERIFY(!canvas.grab().isNull());

        // ScreenMap Active VIC-II Sprite Overlay vs customMapActive suppression.
        State overlay_state;
        overlay_state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        vchar64::SpriteBank overlay_sprites;
        vchar64::HardwareSprite solid_sprite;
        solid_sprite.color = 2U; // Bright red
        solid_sprite.multicolor = false;
        solid_sprite.pixels.fill(0xFFU);
        overlay_sprites.sprites.push_back(solid_sprite);
        std::vector<vchar64::vice::ViceSpriteMeta> overlay_meta(1U);
        overlay_meta[0].vicX = vchar64::kVicBorderOriginX + 16;
        overlay_meta[0].vicY = vchar64::kVicBorderOriginY + 16;

        canvas.setViewMode(ViceViewportCanvas::ViewMode::ScreenMap);
        canvas.setSource(&overlay_state, nullptr);
        canvas.setZoomFactor(1.0, std::nullopt);
        canvas.setCameraState(ViewportCanvas::CameraState { 1.0, QPointF(160.0, 100.0) });
        canvas.setSpriteOverlayEnabled(true);
        canvas.setCustomMapActive(false);
        canvas.setActiveVicSprites(overlay_sprites, overlay_meta);
        QApplication::processEvents();
        const QImage with_overlay = canvas.grab().toImage();

        canvas.setCustomMapActive(true);
        QApplication::processEvents();
        const QImage without_overlay = canvas.grab().toImage();
        QVERIFY(with_overlay != without_overlay);

        // Over-cap TileAtlasCache direct viewport fallback (!canCacheAtlas(*state, true)).
        State over_cap_state;
        over_cap_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        State::TileProperties large_props;
        large_props.size = QSize(16, 16);
        large_props.interleaved = 1;
        large_props.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        large_props.tileCount = 260; // 260 * 128 * 128 = 4,259,840 > 4M color-layer cap
        std::vector<uint16_t> large_table(static_cast<size_t>(260 * 16 * 16), uint16_t { 0U });
        QVERIFY(over_cap_state.setTileTableDirect(large_props, std::move(large_table)));
        QVERIFY(!TileAtlasCache::canCacheAtlas(over_cap_state, true));

        TileAtlasCache over_cap_atlas;
        canvas.setCustomMapActive(false);
        canvas.setSpriteOverlayEnabled(false);
        canvas.setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
        canvas.setSource(&over_cap_state, &over_cap_atlas);
        canvas.setZoomFactor(1.0, std::nullopt);
        QVERIFY(!canvas.grab().isNull());
    }

    // Run Pass A and Pass B analysis on Rambo for MemoryMapBar and DiscoverySidebar tests.
    const vchar64::vice::ViceAnalysisResult pass_a = vchar64::vice::AnalyzeViceSnapshot(*rambo_snap, 0);
    QVERIFY(!pass_a.wasCanceled);
    const vchar64::vice::ViceMapScanResult pass_b = vchar64::vice::ScanViceMapDiscoveries(
        *rambo_snap,
        0,
        67,
        vchar64::vice::ViceMapLayout::kRowMajorFlipY,
        { { 0xEF00, 68 * 64 } });
    QVERIFY(!pass_b.wasCanceled);

    // 4. ViceMemoryMapBar: 256-page paint, stacked pins, hover tooltip, click, drag, kSpritesOnly.
    {
        ViceMemoryMapBar bar;
        bar.resize(640, 36);
        bar.setPageMap(pass_a.pageMap);
        bar.setPins({
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x7800U, 2048, true, true },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x4000U, 1024, true, false },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kMapData, 0x4000U, 1024, true, false },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kSpriteBank, 0x5440U, 135 * 64, true, false },
        });
        bar.show();
        QApplication::processEvents();

        QCOMPARE(bar.height(), 36);
        QVERIFY(!bar.grab().isNull());

        // Overlapping SR and MP pins at $4000 must stack without intersecting.
        const QRect sr_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kScreenRam);
        const QRect mp_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kMapData);
        QVERIFY(!sr_badge.isEmpty());
        QVERIFY(!mp_badge.isEmpty());
        QVERIFY(!sr_badge.intersects(mp_badge));

        // Three overlapping pins at $4000 (CS, SR, MP) must all stay mutually non-intersecting.
        {
            ViceMemoryMapBar triple_bar;
            triple_bar.resize(640, 36);
            triple_bar.setPins({
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x4000U, 2048, true, true },
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x4000U, 1024, true, false },
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kMapData, 0x4000U, 1024, true, false },
            });
            const QRect b_cs = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
            const QRect b_sr = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kScreenRam);
            const QRect b_mp = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kMapData);
            QVERIFY(!b_cs.isEmpty() && !b_sr.isEmpty() && !b_mp.isEmpty());
            QVERIFY(!b_cs.intersects(b_sr));
            QVERIFY(!b_cs.intersects(b_mp));
            QVERIFY(!b_sr.intersects(b_mp));
            QVERIFY(!triple_bar.grab().isNull());
        }

        // Hover over $D000 charset page updates tooltip with hex range and kind.
        const QPoint d000_pt = bar.pointForAddress(0xD000U);
        QMouseEvent hover_ev(
            QEvent::MouseMove,
            QPointF(d000_pt),
            bar.mapToGlobal(QPointF(d000_pt)),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&bar, &hover_ev);
        QVERIFY(bar.toolTip().contains(QStringLiteral("$D000")));
        QVERIFY(bar.toolTip().contains(QStringLiteral("Charset")));

        // Click classified $D000 Charset region.
        QSignalSpy region_spy(&bar, &ViceMemoryMapBar::regionActivated);
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, d000_pt);
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kCharset);
        QCOMPARE(region_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xD000U });

        // Click CS pin without dragging emits pinClicked.
        QSignalSpy pin_click_spy(&bar, &ViceMemoryMapBar::pinClicked);
        const QRect cs_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
        QVERIFY(!cs_badge.isEmpty());
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, cs_badge.center());
        QCOMPARE(pin_click_spy.count(), 1);
        QCOMPARE(
            pin_click_spy.at(0).at(0).value<ViceMemoryMapBar::PinKind>(),
            ViceMemoryMapBar::PinKind::kCharset);
        QCOMPARE(pin_click_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x7800U });

        // Drag CS pin horizontally emits pinDragged and pinDragFinished.
        QSignalSpy drag_spy(&bar, &ViceMemoryMapBar::pinDragged);
        QSignalSpy drag_done_spy(&bar, &ViceMemoryMapBar::pinDragFinished);
        const QPoint drag_start = cs_badge.center();
        const QPoint drag_end(bar.pointForAddress(0xA000U).x(), drag_start.y());
        QMouseEvent press_ev(
            QEvent::MouseButtonPress,
            QPointF(drag_start),
            bar.mapToGlobal(QPointF(drag_start)),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent move_ev(
            QEvent::MouseMove,
            QPointF(drag_end),
            bar.mapToGlobal(QPointF(drag_end)),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent release_ev(
            QEvent::MouseButtonRelease,
            QPointF(drag_end),
            bar.mapToGlobal(QPointF(drag_end)),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&bar, &press_ev);
        QApplication::sendEvent(&bar, &move_ev);
        QApplication::sendEvent(&bar, &release_ev);

        QVERIFY(drag_spy.count() >= 1);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(
            drag_done_spy.at(0).at(0).value<ViceMemoryMapBar::PinKind>(),
            ViceMemoryMapBar::PinKind::kCharset);
        const uint16_t dragged_addr = drag_done_spy.at(0).at(1).value<uint16_t>();
        QVERIFY(dragged_addr >= 0x9C00U && dragged_addr <= 0xA400U);

        // kSpritesOnly hides non-SP pins, preserves kSpriteBank as activePin across setPins/setActivePin,
        // and routes all strip clicks to kSpriteBank.
        bar.setSpritesOnlyMode(true);
        QCOMPARE(bar.activePin(), ViceMemoryMapBar::PinKind::kSpriteBank);
        bar.setPins({
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x7800U, 2048, true, true },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kSpriteBank, 0x5440U, 135 * 64, true, false },
        });
        QCOMPARE(bar.activePin(), ViceMemoryMapBar::PinKind::kSpriteBank);
        bar.setActivePin(ViceMemoryMapBar::PinKind::kCharset);
        QCOMPARE(bar.activePin(), ViceMemoryMapBar::PinKind::kSpriteBank);
        QVERIFY(bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset).isEmpty());
        QVERIFY(!bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kSpriteBank).isEmpty());
        region_spy.clear();
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, d000_pt);
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kSpriteBank);
    }

    // 5. ViceDiscoverySidebar: scanning state, pinned Active VIC, Pass-A/Pass-B lists,
    //    canonical "mapCandidateListWidget", 1-click duplicate-half crop, Undo button, kSpritesOnly.
    {
        ViceDiscoverySidebar sidebar;
        sidebar.resize(240, 720);
        sidebar.show();
        QApplication::processEvents();

        auto* const status_label = sidebar.findChild<QLabel*>(QStringLiteral("discoveryStatusLabel"));
        auto* const active_vic_btn = sidebar.findChild<QPushButton*>(QStringLiteral("activeVicDiscoveryButton"));
        auto* const cs_list = sidebar.findChild<QListWidget*>(QStringLiteral("charsetDiscoveryListWidget"));
        auto* const pal_list = sidebar.findChild<QListWidget*>(QStringLiteral("paletteDiscoveryListWidget"));
        auto* const map_list = sidebar.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        auto* const hint_label = sidebar.findChild<QLabel*>(QStringLiteral("passAMapHintLabel"));
        auto* const crop_btn = sidebar.findChild<QPushButton*>(QStringLiteral("duplicateHalfCropButton"));
        auto* const sp_list = sidebar.findChild<QListWidget*>(QStringLiteral("spriteBankDiscoveryListWidget"));
        auto* const undo_btn = sidebar.findChild<QPushButton*>(QStringLiteral("undoAutoApplyButton"));
        QVERIFY(status_label && active_vic_btn && cs_list && pal_list && map_list
            && hint_label && crop_btn && sp_list && undo_btn);

        // Verify clearAnalysis() clears stale C128 state even when followed directly by setAnalysisResult().
        sidebar.setActiveVicSummary(pass_a.activeVic, true, 1);
        QVERIFY(active_vic_btn->text().contains(QStringLiteral("C128")));
        sidebar.clearAnalysis();
        sidebar.setAnalysisResult(pass_a);
        QVERIFY(!active_vic_btn->text().contains(QStringLiteral("C128")));
        sidebar.clearAnalysis();

        // Immediate Active VIC pin + non-blocking scanning indicator before Pass-A finishes.
        sidebar.setActiveVicSummary(pass_a.activeVic, false, 0);
        sidebar.setScanning(true);
        QVERIFY(status_label->text().contains(QStringLiteral("Scanning 64 KiB RAM")));

        QSignalSpy active_vic_spy(&sidebar, &ViceDiscoverySidebar::activeVicActivated);
        active_vic_btn->click();
        QCOMPARE(active_vic_spy.count(), 1);

        // Apply Rambo gameplay palette ($D021=11 Dark Grey, $D022=0, $D023=8) with default
        // PEN_FOREGROUND=11 so VIC-II Multicolor pen 11 masks to 11 & 7 = 3 (Cyan).
        vchar64::vice::VicePaletteOverrides rambo_pal;
        rambo_pal.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 0U };
        rambo_pal.globalForeground = uint8_t { 11U };
        session.setPaletteOverrides(rambo_pal);
        QVERIFY(session.syncDirtyStages() != 0U);

        // Populate Pass-A analysis and refresh UI-thread thumbnails.
        sidebar.setAnalysisResult(pass_a);
        QVERIFY(!active_vic_btn->text().contains(QStringLiteral("C128")));
        sidebar.refreshThumbnails(
            session.previewState(),
            rambo_snap.get(),
            0,
            vchar64::vice::ViceMapLayout::kRowMajorFlipY,
            false);
        QVERIFY(!sidebar.isScanning());
        QVERIFY(hint_label->isVisible());
        sidebar.setTileTableActive(true);
        QVERIFY(!hint_label->isVisible());

        // Verify Charset card ($D000) has 32x32 Multicolor thumbnail containing Cyan (11 & 7 = 3)
        // pixels and emits charsetDiscoveryActivated.
        QSignalSpy cs_spy(&sidebar, &ViceDiscoverySidebar::charsetDiscoveryActivated);
        int cs_d000_row = -1;
        for (int row = 0; row < cs_list->count(); ++row) {
            if (cs_list->item(row)->text().contains(QStringLiteral("$D000"))) {
                cs_d000_row = row;
                break;
            }
        }
        QVERIFY(cs_d000_row >= 0);
        const QIcon cs_d000_icon = cs_list->item(cs_d000_row)->icon();
        QVERIFY(!cs_d000_icon.isNull());
        const QImage cs_d000_img = cs_d000_icon.pixmap(32, 32).toImage();
        const QColor expected_cyan = Palette::getColor(3);
        bool found_cyan_pixel = false;
        for (int py = 1; py < cs_d000_img.height() - 1 && !found_cyan_pixel; ++py) {
            for (int px = 1; px < cs_d000_img.width() - 1; ++px) {
                if (cs_d000_img.pixelColor(px, py) == expected_cyan) {
                    found_cyan_pixel = true;
                    break;
                }
            }
        }
        QVERIFY2(found_cyan_pixel, "Expected VIC-II Multicolor pen 11 (11 & 7 = 3 Cyan) in Rambo $D000 thumbnail");
        emit cs_list->itemClicked(cs_list->item(cs_d000_row));
        QCOMPARE(cs_spy.count(), 1);
        QCOMPARE(cs_spy.at(0).at(0).value<vchar64::vice::CharsetDiscovery>().address, uint16_t { 0xD000U });

        // Verify 6502 Palette card ($1745) emits paletteClusterActivated.
        QSignalSpy pal_spy(&sidebar, &ViceDiscoverySidebar::paletteClusterActivated);
        int pal_1745_row = -1;
        for (int row = 0; row < pal_list->count(); ++row) {
            if (pal_list->item(row)->text().contains(QStringLiteral("$1745"))) {
                pal_1745_row = row;
                break;
            }
        }
        QVERIFY(pal_1745_row >= 0);
        emit pal_list->itemClicked(pal_list->item(pal_1745_row));
        QCOMPARE(pal_spy.count(), 1);
        const auto cluster = pal_spy.at(0).at(0).value<vchar64::vice::VicRegisterCluster>();
        QCOMPARE(cluster.codeAddress, uint16_t { 0x1745U });
        QCOMPARE(cluster.d021, std::optional<uint8_t> { 11U });
        QCOMPARE(cluster.d022, std::optional<uint8_t> { 0U });
        QCOMPARE(cluster.d023, std::optional<uint8_t> { 8U });

        // Verify Sprite Bank card ($5440, 135 sprites) emits spriteBankDiscoveryActivated.
        QSignalSpy sp_spy(&sidebar, &ViceDiscoverySidebar::spriteBankDiscoveryActivated);
        int sp_5440_row = -1;
        for (int row = 0; row < sp_list->count(); ++row) {
            if (sp_list->item(row)->text().contains(QStringLiteral("$5440"))) {
                sp_5440_row = row;
                break;
            }
        }
        QVERIFY(sp_5440_row >= 0);
        QVERIFY(!sp_list->item(sp_5440_row)->icon().isNull());
        emit sp_list->itemClicked(sp_list->item(sp_5440_row));
        QCOMPARE(sp_spy.count(), 1);
        const auto sp_bank = sp_spy.at(0).at(0).value<vchar64::vice::SpriteBankDiscovery>();
        QCOMPARE(sp_bank.startAddress, uint16_t { 0x5440U });
        QCOMPARE(sp_bank.spriteCount, 135);

        // Apply Pass-B map discoveries -> exact "$E000 (16x238)" text + 1-click Crop 16x119 chip.
        sidebar.setMapDiscoveries(pass_b.mapDiscoveries, false);
        sidebar.refreshThumbnails(
            session.previewState(),
            rambo_snap.get(),
            0,
            vchar64::vice::ViceMapLayout::kRowMajorFlipY,
            false);
        int map_e000_row = -1;
        for (int row = 0; row < map_list->count(); ++row) {
            if (map_list->item(row)->text() == QStringLiteral("$E000 (16x238)")) {
                map_e000_row = row;
                break;
            }
        }
        QVERIFY2(map_e000_row >= 0, "Expected exact \"$E000 (16x238)\" entry in mapCandidateListWidget");
        QVERIFY(!map_list->item(map_e000_row)->icon().isNull());

        QSignalSpy map_spy(&sidebar, &ViceDiscoverySidebar::mapDiscoveryActivated);
        emit map_list->itemClicked(map_list->item(map_e000_row));
        QCOMPARE(map_spy.count(), 1);
        QCOMPARE(map_spy.at(0).at(0).value<vchar64::vice::MapDiscovery>().address, uint16_t { 0xE000U });

        QVERIFY(crop_btn->isVisible());
        QVERIFY(crop_btn->text().contains(QStringLiteral("Crop 16x119")));
        QSignalSpy crop_chip_spy(&sidebar, &ViceDiscoverySidebar::mapDuplicateHalfCropActivated);
        crop_btn->click();
        QCOMPARE(crop_chip_spy.count(), 1);
        QCOMPARE(crop_chip_spy.at(0).at(1).toRect(), QRect(0, 119, 16, 119));

        // Undo Last Auto-Apply button.
        QVERIFY(!undo_btn->isEnabled());
        sidebar.setCanUndoAutoApply(true);
        QVERIFY(undo_btn->isEnabled());
        QSignalSpy undo_spy(&sidebar, &ViceDiscoverySidebar::undoAutoApplyRequested);
        undo_btn->click();
        QCOMPARE(undo_spy.count(), 1);

        // kSpritesOnly hides Charsets, Palettes, Maps, and Crop chip while keeping Active VIC + Sprite Banks.
        sidebar.setSpritesOnlyMode(true);
        QVERIFY(!cs_list->isVisible());
        QVERIFY(!pal_list->isVisible());
        QVERIFY(!map_list->isVisible());
        QVERIFY(!crop_btn->isVisible());
        QVERIFY(active_vic_btn->isVisible());
        QVERIFY(sp_list->isVisible());
        QVERIFY(!sidebar.grab().isNull());
    }

    // 5b. Finding 3 regression: Under single-click-activate QStyle (SH_ItemView_ActivateItemOnSingleClick == 1),
    //     ViceDiscoverySidebar guards itemClicked() so itemClicked + itemActivated emits each signal only once.
    {
        ScopedDarkFusionThemeRestore restore_theme;
        QApplication::setStyle(new SingleClickActivateProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))));

        ViceDiscoverySidebar single_click_sidebar;
        single_click_sidebar.setAnalysisResult(pass_a);
        single_click_sidebar.setMapDiscoveries(pass_b.mapDiscoveries, false);

        auto* const sc_cs_list = single_click_sidebar.findChild<QListWidget*>(QStringLiteral("charsetDiscoveryListWidget"));
        auto* const sc_pal_list = single_click_sidebar.findChild<QListWidget*>(QStringLiteral("paletteDiscoveryListWidget"));
        auto* const sc_map_list = single_click_sidebar.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        auto* const sc_sp_list = single_click_sidebar.findChild<QListWidget*>(QStringLiteral("spriteBankDiscoveryListWidget"));
        QVERIFY(sc_cs_list && sc_pal_list && sc_map_list && sc_sp_list);
        QVERIFY(sc_cs_list->count() > 0 && sc_pal_list->count() > 0 && sc_map_list->count() > 0 && sc_sp_list->count() > 0);

        QSignalSpy sc_cs_spy(&single_click_sidebar, &ViceDiscoverySidebar::charsetDiscoveryActivated);
        QSignalSpy sc_pal_spy(&single_click_sidebar, &ViceDiscoverySidebar::paletteClusterActivated);
        QSignalSpy sc_map_spy(&single_click_sidebar, &ViceDiscoverySidebar::mapDiscoveryActivated);
        QSignalSpy sc_sp_spy(&single_click_sidebar, &ViceDiscoverySidebar::spriteBankDiscoveryActivated);

        emit sc_cs_list->itemClicked(sc_cs_list->item(0));
        emit sc_cs_list->itemActivated(sc_cs_list->item(0));
        QCOMPARE(sc_cs_spy.count(), 1);

        emit sc_pal_list->itemClicked(sc_pal_list->item(0));
        emit sc_pal_list->itemActivated(sc_pal_list->item(0));
        QCOMPARE(sc_pal_spy.count(), 1);

        emit sc_map_list->itemClicked(sc_map_list->item(0));
        emit sc_map_list->itemActivated(sc_map_list->item(0));
        QCOMPARE(sc_map_spy.count(), 1);

        emit sc_sp_list->itemClicked(sc_sp_list->item(0));
        emit sc_sp_list->itemActivated(sc_sp_list->item(0));
        QCOMPARE(sc_sp_spy.count(), 1);
    }
}

void TestGuiWorkflows::testViceStudioDiscoveryCanvasCropC128AndAsyncTeardown()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setLastViceSnapshotPath(QString());
    Preferences::getInstance().setViceDialogGeometry(QByteArray());
    Preferences::getInstance().setViceSidebarVisible(true);

    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo.vsf");
    const QString race128_path = QStringLiteral(SOURCE_DIR "/tests/the_race_128_vice3.vsf");
    const QString bluemax_path = QStringLiteral(SOURCE_DIR "/tests/bluemax.vsf");
    const QString mario_path = QStringLiteral(SOURCE_DIR "/tests/super-mario-vice3.6.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));
    QVERIFY2(QFileInfo::exists(race128_path), qPrintable(race128_path));
    QVERIFY2(QFileInfo::exists(bluemax_path), qPrintable(bluemax_path));
    QVERIFY2(QFileInfo::exists(mario_path), qPrintable(mario_path));

    // 1. 2-Column Responsive Sidebar (1280x860 open vs 880x650 auto-collapse),
    //    "Show Discovered Maps" toggle, collapsed Advanced RAM Options findChild,
    //    and Preferences geometry/sidebar persistence.
    {
        ImportVICEDialog vdlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const toggle_btn = vdlg.findChild<QPushButton*>(QStringLiteral("toggleSidebarButton"));
        auto* const show_maps_btn = vdlg.findChild<QPushButton*>(QStringLiteral("showDiscoveredMapsButton"));
        auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const adv_drawer = vdlg.findChild<QWidget*>(QStringLiteral("charsetAdvancedDrawer"));
        auto* const unaligned_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        auto* const cram_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("customColorRamCheck"));
        QVERIFY(sidebar && toggle_btn && show_maps_btn && tabs && adv_drawer && unaligned_cb && cram_cb);

        // Advanced RAM Options drawer starts collapsed yet all child controls resolve cleanly.
        QVERIFY(!adv_drawer->isVisible());
        QVERIFY(sidebar->isVisible());
        tabs->setCurrentIndex(2);
        QApplication::processEvents();
        QVERIFY(!show_maps_btn->isVisible());

        // Resizing below 1000 px auto-collapses the sidebar and reveals "Show Discovered Maps".
        vdlg.resize(880, 650);
        QApplication::processEvents();
        QVERIFY(!sidebar->isVisible());
        QVERIFY(show_maps_btn->isVisible());

        // Clicking "Show Discovered Maps" re-opens the sidebar and hides the shortcut button.
        show_maps_btn->click();
        QApplication::processEvents();
        QVERIFY(sidebar->isVisible());
        QVERIFY(!show_maps_btn->isVisible());
        QCOMPARE(Preferences::getInstance().getViceSidebarVisible(), true);

        // Explicit sidebar toggle off persists to Preferences and reveals "Show Discovered Maps".
        toggle_btn->click();
        QApplication::processEvents();
        QVERIFY(!sidebar->isVisible());
        QVERIFY(show_maps_btn->isVisible());
        QCOMPARE(Preferences::getInstance().getViceSidebarVisible(), false);

        vdlg.reject();
        QVERIFY(!Preferences::getInstance().getViceDialogGeometry().isEmpty());

        // Fresh dialog honors persisted sidebar-hidden preference even at 1280x860.
        ImportVICEDialog reopened(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        reopened.resize(1280, 860);
        reopened.show();
        QApplication::processEvents();
        auto* const reopened_sidebar = reopened.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        QVERIFY(reopened_sidebar != nullptr);
        QVERIFY(!reopened_sidebar->isVisible());
    }
    Preferences::getInstance().setViceSidebarVisible(true);
    Preferences::getInstance().setViceDialogGeometry(QByteArray());

    // 2. Async Smart Discovery on rambo.vsf: Charset ($D000), 6502 Palette ($1745),
    //    Undo Last Auto-Apply, Sprite Bank ($5440), Pass-B 8x8 Flip-Y -> 1-click "Crop 16x119",
    //    Map -> Tileset cross-link, CRT/Grid paint, and cropped New Project + Merge finalization.
    {
        State merge_target;
        merge_target.clearUndoStack();

        ImportVICEDialog vdlg(
            nullptr,
            &merge_target,
            QStringLiteral("rambo_merge_target"),
            ViceImportLaunchMode::kStandard,
            nullptr,
            rambo_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const cs_list = vdlg.findChild<QListWidget*>(QStringLiteral("charsetDiscoveryListWidget"));
        auto* const pal_list = vdlg.findChild<QListWidget*>(QStringLiteral("paletteDiscoveryListWidget"));
        auto* const map_list = vdlg.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        auto* const sp_list = vdlg.findChild<QListWidget*>(QStringLiteral("spriteBankDiscoveryListWidget"));
        auto* const undo_btn = vdlg.findChild<QPushButton*>(QStringLiteral("undoAutoApplyButton"));
        auto* const crop_chip_btn = vdlg.findChild<QPushButton*>(QStringLiteral("duplicateHalfCropButton"));
        auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const char_mode = vdlg.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        auto* const fg_mode = vdlg.findChild<QComboBox*>(QStringLiteral("fgModeCombo"));
        auto* const tile_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        auto* const tile_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        auto* const tile_w = vdlg.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        auto* const tile_h = vdlg.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        auto* const tile_n = vdlg.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        auto* const tile_lay = vdlg.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        auto* const map_lay = vdlg.findChild<QComboBox*>(QStringLiteral("mapLayoutCombo"));
        auto* const sp_ram_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteSourceRamRadio"));
        auto* const sp_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteBankAddrSpin"));
        auto* const sp_count = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteCountSpin"));
        auto* const plan_label = vdlg.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        auto* const tab2_canvas = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab2Preview"));
        auto* const map_canvas = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab3MapPreview"));
        auto* const clear_crop_btn = vdlg.findChild<QPushButton*>(QStringLiteral("mapClearCropButton"));
        auto* const banner_crop_btn = vdlg.findChild<QPushButton*>(QStringLiteral("applyDuplicateHalfCropButton"));
        auto* const crt_check = vdlg.findChild<QCheckBox*>(QStringLiteral("displayCrtCheck"));
        auto* const grid_check = vdlg.findChild<QCheckBox*>(QStringLiteral("displayGridCheck"));
        QVERIFY(sidebar && cs_list && pal_list && map_list && sp_list && undo_btn && crop_chip_btn
            && tabs && cs_spin && char_mode && fg_mode && tile_radio && tile_addr && tile_w && tile_h
            && tile_n && tile_lay && map_lay && sp_ram_radio && sp_addr && sp_count && plan_label
            && tab2_canvas && map_canvas && clear_crop_btn && banner_crop_btn && crt_check && grid_check);

        // Wait for async Pass-A Smart Discovery to populate all 4 sections.
        QTRY_VERIFY_WITH_TIMEOUT(
            !sidebar->isScanning() && cs_list->count() >= 2 && pal_list->count() >= 1
                && sp_list->count() >= 1 && map_list->count() >= 1,
            5000);

        // Click discovered $D000 Charset card.
        int d000_row = -1;
        for (int row = 0; row < cs_list->count(); ++row) {
            if (cs_list->item(row)->text().contains(QStringLiteral("$D000"))) {
                d000_row = row;
                break;
            }
        }
        QVERIFY(d000_row >= 0);
        emit cs_list->itemClicked(cs_list->item(d000_row));
        QCOMPARE(cs_spin->value(), 0xD000);
        QCOMPARE(char_mode->currentIndex(), 1); // Multicolor
        QVERIFY(vdlg.previewState()->isMulticolorMode());
        QVERIFY(undo_btn->isEnabled());

        // Click discovered $1745 6502 Palette card ($D021=11, $D022=0, $D023=8).
        const int bg_before_palette = vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND);
        int pal_1745_row = -1;
        for (int row = 0; row < pal_list->count(); ++row) {
            if (pal_list->item(row)->text().contains(QStringLiteral("$1745"))) {
                pal_1745_row = row;
                break;
            }
        }
        QVERIFY(pal_1745_row >= 0);
        emit pal_list->itemClicked(pal_list->item(pal_1745_row));
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 0);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 8);

        // Finding 3 regression: double-click / double-activation of the same discovery card
        // must NOT clobber "Undo Last Auto-Apply" with a no-op snapshot.
        emit pal_list->itemActivated(pal_list->item(pal_1745_row));
        emit pal_list->itemClicked(pal_list->item(pal_1745_row));
        QVERIFY(undo_btn->isEnabled());

        // Click "Undo Last Auto-Apply" -> restores original prior palette & disables Undo button.
        undo_btn->click();
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), bg_before_palette);
        QVERIFY(!undo_btn->isEnabled());

        // Re-apply $1745 gameplay palette & jump to $5440 Sprite Bank (135 sprites).
        emit pal_list->itemClicked(pal_list->item(pal_1745_row));
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);

        int sp_5440_row = -1;
        for (int row = 0; row < sp_list->count(); ++row) {
            if (sp_list->item(row)->text().contains(QStringLiteral("$5440"))) {
                sp_5440_row = row;
                break;
            }
        }
        QVERIFY(sp_5440_row >= 0);
        emit sp_list->itemClicked(sp_list->item(sp_5440_row));
        QCOMPARE(tabs->currentIndex(), 3);
        QVERIFY(sp_ram_radio->isChecked());
        QCOMPARE(sp_addr->value(), 0x5440);
        QCOMPARE(sp_count->value(), 135);

        // Configure Rambo 8x8 Flip-Y Tile Table -> triggers async Pass-B map discovery.
        fg_mode->setCurrentIndex(2); // Global
        tabs->setCurrentIndex(1);
        tile_radio->setChecked(true);
        tile_addr->setValue(0xEF00);
        tile_w->setValue(8);
        tile_h->setValue(8);
        tile_n->setValue(68);
        tile_lay->setCurrentIndex(1); // Interleaved (Flip-Y)

        tabs->setCurrentIndex(2);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning() && map_list->count() > 0, 5000);
        int e000_row = -1;
        for (int row = 0; row < map_list->count(); ++row) {
            if (map_list->item(row)->text() == QStringLiteral("$E000 (16x238)")) {
                e000_row = row;
                break;
            }
        }
        QVERIFY(e000_row >= 0);
        emit map_list->itemClicked(map_list->item(e000_row));
        map_lay->setCurrentIndex(1); // Row-Major (Flip-Y) -> triggers Pass B with Flip-Y crop coords
        QTRY_VERIFY_WITH_TIMEOUT(
            !sidebar->isScanning() && crop_chip_btn->isVisible()
                && crop_chip_btn->text().contains(QStringLiteral("Crop 16x119")),
            5000);

        // Map -> Tileset click cross-link: clicking a map cell switches to Tab 2 and highlights tile.
        const QPoint target_cell(2, 2);
        const int expected_tile = static_cast<int>(vdlg.previewState()->map()[2U * 16U + 2U]);
        emit map_canvas->cellActivated(target_cell);
        QApplication::processEvents();
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(tab2_canvas->highlightedCell().has_value());
        const int tileset_cols = std::max(1, 32 / 8); // 4
        QCOMPARE(*tab2_canvas->highlightedCell(), QPoint(expected_tile % tileset_cols, expected_tile / tileset_cols));

        // Toggle Grid + CRT preview and grab canvases cleanly.
        tabs->setCurrentIndex(2);
        grid_check->setChecked(true);
        crt_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(!map_canvas->grab().isNull());
        crt_check->setChecked(false);
        grid_check->setChecked(false);

        // Click 1-click "Crop 16x119" chip -> previewState stays 16x238 (non-destructive),
        // footer readout reports "16x119 (cropped from 16x238)", Clear Crop reveals Tab 3 banner.
        crop_chip_btn->click();
        QApplication::processEvents();
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(16, 238));
        QVERIFY2(
            plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")),
            qPrintable(plan_label->text()));
        QVERIFY(clear_crop_btn->isEnabled());
        QVERIFY(!banner_crop_btn->isVisible());

        clear_crop_btn->click();
        QApplication::processEvents();
        QVERIFY(!clear_crop_btn->isEnabled());
        QVERIFY(banner_crop_btn->isVisible());
        banner_crop_btn->click();
        QApplication::processEvents();
        QVERIFY(clear_crop_btn->isEnabled());
        QVERIFY(plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")));

        // Export & Import .vchar64vice.json recipe round-trip via QTemporaryDir.
        QTemporaryDir recipe_tmp;
        QVERIFY(recipe_tmp.isValid());
        const QString recipe_path = recipe_tmp.filePath(QStringLiteral("rambo_test.vchar64vice.json"));
        QVERIFY(vdlg.exportRecipeToFile(recipe_path));
        QFile exported_file(recipe_path);
        QVERIFY(exported_file.open(QIODevice::ReadOnly));
        const QByteArray exported_bytes = exported_file.readAll();
        QVERIFY(exported_bytes.contains("\"schemaVersion\": 2"));
        QVERIFY(exported_bytes.contains("\"mapCropRect\""));

        auto* const reset_btn = vdlg.findChild<QPushButton*>(QStringLiteral("resetVicButton"));
        QVERIFY(reset_btn != nullptr);
        reset_btn->click();
        QCOMPARE(cs_spin->value(), 0x7800);
        QCOMPARE(tile_w->value(), 2);
        QCOMPARE(tile_h->value(), 2);
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(40, 25));

        // Save a Standard-1x1 recipe while reset, then re-import the Tile Table recipe (starts Pass B),
        // clear crop to verify the duplicate-half banner, and load the Standard-1x1 recipe to prove
        // Pass-A maps are restored and stale Pass-B banners clear cleanly.
        const QString std_recipe_path = recipe_tmp.filePath(QStringLiteral("rambo_standard.vchar64vice.json"));
        QVERIFY(vdlg.exportRecipeToFile(std_recipe_path));

        QVERIFY(vdlg.importRecipeFromFile(recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        clear_crop_btn->click();
        QApplication::processEvents();
        QVERIFY(banner_crop_btn->isVisible());

        QVERIFY(vdlg.importRecipeFromFile(std_recipe_path));
        QApplication::processEvents();
        QVERIFY(!banner_crop_btn->isVisible());
        QVERIFY(vdlg.previewState()->getMapSize() == QSize(40, 25));

        QVERIFY(vdlg.importRecipeFromFile(recipe_path));
        QCOMPARE(cs_spin->value(), 0xD000);
        QCOMPARE(vdlg.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
        QCOMPARE(vdlg.previewState()->getTileProperties().size, QSize(8, 8));
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(16, 238));
        QVERIFY(plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")));

        // Accept in New Project mode -> finalized State has cropped 16x119 map!
        vdlg.accept();
        std::unique_ptr<State> finalized_new = vdlg.takeImportedState();
        QVERIFY(finalized_new != nullptr);
        QCOMPARE(finalized_new->getMapSize(), QSize(16, 119));
        QCOMPARE(finalized_new->getTileProperties().size, QSize(8, 8));
        QCOMPARE(finalized_new->spriteBank().sprites.size(), size_t { 135U });

        // Merge into Current Project with the same exported cropped recipe -> 16x119 tab + 1-step Undo.
        ImportVICEDialog merge_dlg(
            nullptr,
            &merge_target,
            QStringLiteral("rambo_merge_target"),
            ViceImportLaunchMode::kStandard,
            nullptr,
            rambo_path);
        QVERIFY(merge_dlg.importRecipeFromFile(recipe_path));
        auto* const target_current = merge_dlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QVERIFY(target_current != nullptr);
        target_current->setChecked(true);
        merge_dlg.accept();

        const vchar64::ViceMergePayload payload = merge_dlg.takeMergePayload();
        const vchar64::ViceMergeSelection sel = merge_dlg.mergeSelection();
        QCOMPARE(payload.mapSize, QSize(16, 119));
        const auto merge_res = vchar64::ApplyViceMergeToState(merge_target, payload, sel);
        QVERIFY2(merge_res.isOk(), qPrintable(merge_res.errorMessage()));
        QCOMPARE(merge_target.getMapCount(), 2);
        QCOMPARE(merge_target.getMapSize(1), QSize(16, 119));
        merge_target.undo();
        QCOMPARE(merge_target.getMapCount(), 1);
    }

    // 2b. Findings 1 & 2 regressions:
    //     - Switching from Rambo's Flip-Y Custom Map back to Live Screen RAM decodes row 0
    //       from screenRamAddress ($4000) in 1-byte Row-Major order and reports linear hover addresses.
    //     - Unchecking footerTilesetCheck in New Project mode disables footerMapCheck and
    //       produces a clean 1x1 Formulaic project with empty tileTable() and blank 40x25 map.
    {
        const QString rambo_recipe_path = QStringLiteral(SOURCE_DIR "/examples/rambo_gameplay.vchar64vice.json");
        QVERIFY2(QFileInfo::exists(rambo_recipe_path), qPrintable(rambo_recipe_path));
        const auto rambo_snap_res = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY(rambo_snap_res.isOk());
        const uint8_t* const rambo_ram = rambo_snap_res.value()->ramBankData(0);

        ImportVICEDialog vdlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const map_screen_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("mapSourceScreenRadio"));
        auto* const map_custom_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        auto* const map_canvas = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab3MapPreview"));
        auto* const map_hover_label = vdlg.findChild<QLabel*>(QStringLiteral("tab3MapHoverLabel"));
        auto* const std_layout_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("layoutStandardRadio"));
        auto* const footer_ts = vdlg.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
        auto* const footer_map = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        auto* const plan_label = vdlg.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        QVERIFY(sidebar && tabs && map_screen_radio && map_custom_radio && map_canvas
            && map_hover_label && std_layout_radio && footer_ts && footer_map && plan_label);

        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(vdlg.importRecipeFromFile(rambo_recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(map_custom_radio->isChecked());
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(16, 238));

        // Finding 1a: Switch from Flip-Y Custom Map back to Live Screen RAM while 8x8 tiles are active.
        tabs->setCurrentIndex(2);
        map_screen_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(5, 3));
        for (int x = 0; x < 5; ++x) {
            const uint8_t raw = rambo_ram[0x4000U + static_cast<size_t>(x)];
            const int expected = (raw < 68U) ? static_cast<int>(raw) : 0;
            QCOMPARE(vdlg.previewState()->getTileIndexFromMap(QPoint(x, 0)), expected);
        }

        // Finding 1b: Tab 3 hover on tiled Live Screen RAM uses linear offset (1*5 + 1 = 6 -> $4006),
        // matching RipMapBuffers(), rather than stride-40*tile_h ($4148).
        emit map_canvas->hoveredCellChanged(QPoint(1, 1));
        QVERIFY2(
            map_hover_label->text().contains(QStringLiteral("$4006")),
            qPrintable(map_hover_label->text()));

        // Finding 1c: Switch to Standard 1x1 while Flip-Y is still remembered on the disabled combo;
        // Live Screen RAM (40x25) must decode row 0..24 top-to-bottom from $4000 verbatim.
        std_layout_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(vdlg.previewState()->getMapSize(), QSize(40, 25));
        bool has_asymmetric_vertical_row = false;
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const size_t offset = static_cast<size_t>(y * 40 + x);
                const size_t flipped_offset = static_cast<size_t>((24 - y) * 40 + x);
                if (rambo_ram[0x4000U + offset] != rambo_ram[0x4000U + flipped_offset]) {
                    has_asymmetric_vertical_row = true;
                }
                QCOMPARE(
                    vdlg.previewState()->getTileIndexFromMap(QPoint(x, y)),
                    static_cast<int>(rambo_ram[0x4000U + offset]));
            }
        }
        QVERIFY(has_asymmetric_vertical_row);

        // Finding 2: Re-import Rambo's Arbitrary Tile Table recipe in New Project mode and test
        // that unchecking footerTilesetCheck disables footerMapCheck and strips the Arbitrary tileset.
        QVERIFY(vdlg.importRecipeFromFile(rambo_recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(footer_ts->isEnabled() && footer_ts->isChecked());
        QVERIFY(footer_map->isEnabled() && footer_map->isChecked());

        footer_ts->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!footer_map->isEnabled());
        QVERIFY(!plan_label->text().contains(QStringLiteral("Tileset")));
        QVERIFY(!plan_label->text().contains(QStringLiteral("Map")));

        footer_ts->setChecked(true);
        QApplication::processEvents();
        QVERIFY(footer_map->isEnabled());

        footer_ts->setChecked(false);
        QApplication::processEvents();
        vdlg.accept();
        std::unique_ptr<State> finalized_no_tileset = vdlg.takeImportedState();
        QVERIFY(finalized_no_tileset != nullptr);
        QVERIFY(!finalized_no_tileset->isArbitraryTileLayout());
        QCOMPARE(finalized_no_tileset->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(finalized_no_tileset->getTileProperties().size, QSize(1, 1));
        QVERIFY(finalized_no_tileset->tileTable().empty());
        QCOMPARE(finalized_no_tileset->getMapSize(), QSize(40, 25));
        QCOMPARE(finalized_no_tileset->getTileIndexFromMap(QPoint(0, 0)), 0x20);
    }

    // 3. ViceMemoryMapBar interactive click routing & pin drag updating ViceRipSession.
    {
        ImportVICEDialog vdlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const bar = vdlg.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const sr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        auto* const map_custom_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        auto* const sp_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteBankAddrSpin"));
        QVERIFY(sidebar && bar && tabs && cs_spin && sr_spin && map_custom_radio && sp_addr);

        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);

        // Click $D000 Charset region on Memory Map Bar -> jumps charsetAddrSpin to $D000 on Tab 0.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xD000U));
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(cs_spin->value(), 0xD000);

        // Click Sprite Bank region on Memory Map Bar -> activates Tab 3 in RAM Bank mode.
        auto* const sp_ram_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteSourceRamRadio"));
        auto* const map_addr_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QVERIFY(sp_ram_radio && map_addr_spin);
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x5600U));
        QCOMPARE(tabs->currentIndex(), 3);
        QVERIFY(sp_ram_radio->isChecked());
        QVERIFY(sp_addr->value() >= 0x5000 && sp_addr->value() <= 0x5600);

        // Click $E000 MapData region on Memory Map Bar -> switches to Tab 2 Custom Map @ $E000.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xE100U));
        QCOMPARE(tabs->currentIndex(), 2);
        QVERIFY(map_custom_radio->isChecked());
        QCOMPARE(map_addr_spin->value(), 0xE000);

        // Focus Screen RAM on Tab 0, click unclassified $0800 region -> moves Screen RAM without moving Charset.
        tabs->setCurrentIndex(0);
        sr_spin->setValue(0x4400);
        const int cs_before_unclassified = cs_spin->value();
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x0800U));
        QCOMPARE(cs_spin->value(), cs_before_unclassified);
        QCOMPARE(sr_spin->value(), 0x0800);

        // Drag CS pin across Memory Map Bar -> coalesced drag + release settles cleanly.
        const QRect cs_badge = bar->pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
        QVERIFY(!cs_badge.isEmpty());
        const QPoint drag_start = cs_badge.center();
        const QPoint drag_end(bar->pointForAddress(0x3000U).x(), drag_start.y());
        QMouseEvent press_ev(
            QEvent::MouseButtonPress,
            QPointF(drag_start),
            bar->mapToGlobal(QPointF(drag_start)),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent move_ev(
            QEvent::MouseMove,
            QPointF(drag_end),
            bar->mapToGlobal(QPointF(drag_end)),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent release_ev(
            QEvent::MouseButtonRelease,
            QPointF(drag_end),
            bar->mapToGlobal(QPointF(drag_end)),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(bar, &press_ev);
        QApplication::sendEvent(bar, &move_ev);
        QApplication::sendEvent(bar, &release_ev);
        QVERIFY(cs_spin->value() != 0xD000);
        QVERIFY(vdlg.previewState() != nullptr);
    }

    // 4. C128 RAM Bank 0 <-> 1 switching on the_race_128_vice3.vsf & hidden combo on C64.
    {
        ImportVICEDialog vdlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, race128_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const bank_combo = vdlg.findChild<QComboBox*>(QStringLiteral("ramBankCombo"));
        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const telemetry1 = vdlg.findChild<QLabel*>(QStringLiteral("telemetryLine1"));
        QVERIFY(bank_combo && sidebar && telemetry1);

        QVERIFY(bank_combo->isVisible());
        QCOMPARE(bank_combo->count(), 4);
        QCOMPARE(bank_combo->currentIndex(), 0);
        QVERIFY(telemetry1->text().contains(QStringLiteral("C128 B0")));
        const State::CharsetBuffer bank0_charset = vdlg.previewState()->charset();

        bank_combo->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(telemetry1->text().contains(QStringLiteral("C128 B1")));
        QVERIFY(vdlg.previewState()->charset() != bank0_charset);

        // Switching to C64 snapshot hides ramBankCombo cleanly.
        vdlg.setFilepath(bluemax_path);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(!bank_combo->isVisible());
        QVERIFY(telemetry1->text().contains(QStringLiteral("[C64]")));
    }

    // 5. kSpritesOnly Studio filtering: compact size, Tabs 0..2 hidden,
    //    Discovery shows ONLY Active VIC Sprites + Sprite Banks, Memory Map Bar routes to spriteBankAddress.
    {
        State target_state;
        ImportVICEDialog sp_dlg(
            nullptr,
            &target_state,
            QStringLiteral("sprites_only_target"),
            ViceImportLaunchMode::kSpritesOnly,
            nullptr,
            rambo_path);
        QVERIFY(sp_dlg.width() <= 900);
        QVERIFY(sp_dlg.height() <= 680);
        sp_dlg.resize(900, 680);
        sp_dlg.show();
        QApplication::processEvents();

        auto* const tabs = sp_dlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const sidebar = sp_dlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const cs_list = sp_dlg.findChild<QListWidget*>(QStringLiteral("charsetDiscoveryListWidget"));
        auto* const pal_list = sp_dlg.findChild<QListWidget*>(QStringLiteral("paletteDiscoveryListWidget"));
        auto* const map_list = sp_dlg.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        auto* const sp_list = sp_dlg.findChild<QListWidget*>(QStringLiteral("spriteBankDiscoveryListWidget"));
        auto* const bar = sp_dlg.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        auto* const sp_addr = sp_dlg.findChild<QSpinBox*>(QStringLiteral("spriteBankAddrSpin"));
        QVERIFY(tabs && sidebar && cs_list && pal_list && map_list && sp_list && bar && sp_addr);

        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning() && sp_list->count() >= 1, 5000);
        QVERIFY(!tabs->isTabVisible(0) && !tabs->isTabVisible(1) && !tabs->isTabVisible(2));
        QCOMPARE(tabs->currentIndex(), 3);
        QVERIFY(!cs_list->isVisible());
        QVERIFY(!pal_list->isVisible());
        QVERIFY(!map_list->isVisible());
        QVERIFY(sp_list->isVisible());

        // Clicking Memory Map Bar $D000 routes directly to spriteBankAddrSpin without leaving Tab 3.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xD000U));
        QCOMPARE(tabs->currentIndex(), 3);
        QVERIFY(sp_addr->value() >= 0xC800 && sp_addr->value() <= 0xD800);
    }

    // 6. Bitmap -> Text normalization on Memory Map Bar transitions, rising-edge Advanced drawer
    //    collapse persistence, and Crop/Inspect reset across Bitmap & snapshot switches.
    {
        QTemporaryDir bm_tmp;
        QVERIFY(bm_tmp.isValid());
        const QString bitmap_vsf = bm_tmp.filePath(QStringLiteral("studio_bitmap_mc.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

        ImportVICEDialog bm_dlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, bitmap_vsf);
        bm_dlg.resize(1280, 860);
        bm_dlg.show();
        QApplication::processEvents();

        auto* const sidebar = bm_dlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const bar = bm_dlg.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        auto* const char_mode = bm_dlg.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        auto* const cs_spin = bm_dlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const allow_unaligned = bm_dlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        auto* const adv_toggle = bm_dlg.findChild<QToolButton*>(QStringLiteral("charsetAdvancedToggleButton"));
        auto* const adv_drawer = bm_dlg.findChild<QWidget*>(QStringLiteral("charsetAdvancedDrawer"));
        auto* const crop_toggle = bm_dlg.findChild<QPushButton*>(QStringLiteral("mapCropToggleButton"));
        auto* const inspect_btn = bm_dlg.findChild<QPushButton*>(QStringLiteral("inspectTileButton"));
        auto* const map_canvas = bm_dlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab3MapPreview"));
        auto* const bm_hr_radio = bm_dlg.findChild<QRadioButton*>(QStringLiteral("bitmapHiResRadio"));
        auto* const bm_mc_radio = bm_dlg.findChild<QRadioButton*>(QStringLiteral("bitmapMulticolorRadio"));
        QVERIFY(sidebar && bar && char_mode && cs_spin && allow_unaligned && adv_toggle && adv_drawer
            && crop_toggle && inspect_btn && map_canvas && bm_hr_radio && bm_mc_radio);

        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(bm_dlg.previewState()->isBitmapMode());
        QCOMPARE(bm_dlg.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QVERIFY(!inspect_btn->isEnabled());

        // Finding 4a regression: clicking Tab 3's map canvas in Bitmap mode must NOT re-enable
        // the dead "Inspect Tile in Tileset" button.
        emit map_canvas->cellActivated(QPoint(2, 2));
        QApplication::processEvents();
        QVERIFY(!inspect_btn->isEnabled());
        QCOMPARE(inspect_btn->text(), QStringLiteral("Inspect Tile in Tileset"));

        // Populate synthetic Memory Map Bar pages for kCharset ($2000), kBitmap ($6000), kMapData ($E000).
        std::array<vchar64::vice::MemoryRegionKind, 256> synth_pages;
        synth_pages.fill(vchar64::vice::MemoryRegionKind::kUnknownData);
        for (size_t page = 0x20U; page < 0x28U; ++page) {
            synth_pages[page] = vchar64::vice::MemoryRegionKind::kCharset;
        }
        for (size_t page = 0x60U; page < 0x80U; ++page) {
            synth_pages[page] = vchar64::vice::MemoryRegionKind::kBitmap;
        }
        for (size_t page = 0xE0U; page < 0xE8U; ++page) {
            synth_pages[page] = vchar64::vice::MemoryRegionKind::kMapData;
        }
        bar->setPageMap(synth_pages);

        // Finding 4b regression: with Bitmap Hi-Res selected, switching to Text via kCharset
        // and clicking kBitmap on ViceMemoryMapBar must preserve CHARACTER_MODE_BITMAP_HIRES.
        bm_hr_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bm_dlg.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        emit map_canvas->cellActivated(QPoint(1, 1));
        QVERIFY(!inspect_btn->isEnabled());

        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x2000U));
        QCOMPARE(bm_dlg.previewState()->characterMode(), State::CHARACTER_MODE_HIRES);
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x6000U));
        QCOMPARE(bm_dlg.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);

        // Restore Bitmap Multicolor before verifying Bitmap MC -> kCharset -> kBitmap -> kMapData.
        bm_mc_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bm_dlg.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);

        // Bitmap Multicolor -> kCharset click normalizes to Text Multicolor (index 1), NOT ECM (index 2).
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x2000U));
        QCOMPARE(char_mode->currentIndex(), 1);
        QVERIFY(!bm_dlg.previewState()->isBitmapMode());
        QVERIFY(bm_dlg.previewState()->isMulticolorMode());

        // Click kBitmap -> re-enters Bitmap Multicolor cleanly (40x25); then click kMapData -> Text Multicolor (index 1).
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x6000U));
        QVERIFY(bm_dlg.previewState()->isBitmapMode());
        QCOMPARE(bm_dlg.previewState()->getMapSize(), QSize(40, 25));

        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xE000U));
        QCOMPARE(char_mode->currentIndex(), 1);
        QVERIFY(!bm_dlg.previewState()->isBitmapMode());
        QVERIFY(bm_dlg.previewState()->isMulticolorMode());

        // Rising-edge Advanced RAM Options drawer: checking allowUnaligned expands it,
        // manual collapse stays collapsed across subsequent charsetAddrSpin steps.
        auto* const bm_tabs = bm_dlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        QVERIFY(bm_tabs != nullptr);
        bm_tabs->setCurrentIndex(0);
        QApplication::processEvents();
        QVERIFY(!adv_drawer->isVisible());
        allow_unaligned->setChecked(true);
        QApplication::processEvents();
        QVERIFY(adv_drawer->isVisible());
        adv_toggle->click();
        QApplication::processEvents();
        QVERIFY(!adv_drawer->isVisible());
        cs_spin->setValue(cs_spin->value() + 256);
        QApplication::processEvents();
        QVERIFY(!adv_drawer->isVisible());

        // Toggling Crop mode resets unchecked when loading a new snapshot.
        crop_toggle->setChecked(true);
        QVERIFY(map_canvas->isCropModeEnabled());
        bm_dlg.setFilepath(rambo_path);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(!crop_toggle->isChecked());
        QVERIFY(!map_canvas->isCropModeEnabled());
    }

    // 7. 20-iteration rapid open / switch / scan / destroy async teardown stress test (ASan/UBSan gate).
    for (int iter = 0; iter < 20; ++iter) {
        ImportVICEDialog stress_dlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        stress_dlg.setFilepath(race128_path);
        stress_dlg.setFilepath(mario_path);
        if (auto* const scan_btn = stress_dlg.findChild<QPushButton*>(QStringLiteral("scanMapsButton"))) {
            scan_btn->click();
        }
        // Destroy immediately mid-analysis without waiting for worker completion!
    }
    QApplication::processEvents();
}

void TestGuiWorkflows::testViceStudioPonytailAuditRegressions()
{
    ScopedVicePreferencesGuard prefs_guard;
    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    // 1. Finding #2: Clicking a Bitmap Screen cell >= 256 clears charset highlight
    //    and reports out-of-range cell index instead of wrapping modulo 256.
    {
        QTemporaryDir bm_tmp;
        QVERIFY(bm_tmp.isValid());
        const QString bitmap_vsf = bm_tmp.filePath(QStringLiteral("bitmap_cell_click.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

        ImportVICEDialog bm_dlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, bitmap_vsf);
        bm_dlg.resize(1280, 860);
        bm_dlg.show();
        QApplication::processEvents();

        auto* const sidebar = bm_dlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const cs_canvas = bm_dlg.findChild<ViceViewportCanvas*>(QStringLiteral("charsetPreview"));
        auto* const sr_canvas = bm_dlg.findChild<ViceViewportCanvas*>(QStringLiteral("screenPreview"));
        auto* const cs_hover = bm_dlg.findChild<QLabel*>(QStringLiteral("charsetHoverLabel"));
        QVERIFY(sidebar && cs_canvas && sr_canvas && cs_hover);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        QVERIFY(bm_dlg.previewState()->isBitmapMode());

        // Clicking cell (0, 1) -> cell #40 (< 256) highlights (8, 2) on the 16x16 Charset canvas.
        emit sr_canvas->cellActivated(QPoint(0, 1));
        QApplication::processEvents();
        QCOMPARE(cs_canvas->highlightedCell(), std::optional<QPoint>(QPoint(8, 2)));
        QVERIFY2(cs_hover->text().contains(QStringLiteral("$28")), qPrintable(cs_hover->text()));

        // Clicking cell (0, 10) -> cell #400 (>= 256) must NOT wrap to #144 ($90).
        emit sr_canvas->cellActivated(QPoint(0, 10));
        QApplication::processEvents();
        QVERIFY(!cs_canvas->highlightedCell().has_value());
        QVERIFY2(cs_hover->text().contains(QStringLiteral("#400")), qPrintable(cs_hover->text()));
        QVERIFY2(cs_hover->text().contains(QStringLiteral("256")), qPrintable(cs_hover->text()));
        QVERIFY2(!cs_hover->text().contains(QStringLiteral("$90")), qPrintable(cs_hover->text()));
    }

    // 2. Finding #3 & #4 (standalone ViceMemoryMapBar):
    //    - Preserving exact clicked pages on adjacent kMapData / kSpriteBank bands.
    //    - Aligned CS (2 KiB, max $F800) and SR (1 KiB, max $FC00) pin dragging when
    //      allowUnaligned() == false, and 256-byte page dragging when allowUnaligned() == true.
    {
        ViceMemoryMapBar bar;
        bar.resize(640, 36);
        std::array<vchar64::vice::MemoryRegionKind, 256> pages;
        pages.fill(vchar64::vice::MemoryRegionKind::kEmpty);
        for (size_t p = 0x54U; p < 0x58U; ++p) {
            pages[p] = vchar64::vice::MemoryRegionKind::kSpriteBank;
        }
        for (size_t p = 0xE0U; p < 0xE4U; ++p) {
            pages[p] = vchar64::vice::MemoryRegionKind::kMapData;
        }
        bar.setPageMap(pages);
        bar.setPins({
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x2000U, 2048, true, true },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x0400U, 1024, true, false },
        });
        bar.show();
        QApplication::processEvents();

        // Clicking $5600 inside contiguous $5400..$57FF kSpriteBank preserves exact page $5600.
        QSignalSpy region_spy(&bar, &ViceMemoryMapBar::regionActivated);
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, bar.pointForAddress(0x5600U));
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kSpriteBank);
        QCOMPARE(region_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x5600U });

        // Clicking $E200 inside contiguous $E000..$E3FF kMapData preserves exact page $E200.
        region_spy.clear();
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, bar.pointForAddress(0xE200U));
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kMapData);
        QCOMPARE(region_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xE200U });

        // Default allowUnaligned() == false: dragging CS to $2600 snaps to $2000 (2 KiB aligned),
        // and dragging to $FF00 caps at $F800.
        QVERIFY(!bar.allowUnaligned());
        auto drag_pin_to = [&](ViceMemoryMapBar::PinKind kind, uint16_t target_addr) {
            const QRect badge = bar.pinBadgeRect(kind);
            QVERIFY(!badge.isEmpty());
            const QPoint start_pt = badge.center();
            const QPoint end_pt(bar.pointForAddress(target_addr).x(), start_pt.y());
            QMouseEvent press_ev(
                QEvent::MouseButtonPress, QPointF(start_pt), bar.mapToGlobal(QPointF(start_pt)),
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move_ev(
                QEvent::MouseMove, QPointF(end_pt), bar.mapToGlobal(QPointF(end_pt)),
                Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release_ev(
                QEvent::MouseButtonRelease, QPointF(end_pt), bar.mapToGlobal(QPointF(end_pt)),
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&bar, &press_ev);
            QApplication::sendEvent(&bar, &move_ev);
            QApplication::sendEvent(&bar, &release_ev);
        };

        QSignalSpy drag_spy(&bar, &ViceMemoryMapBar::pinDragged);
        QSignalSpy drag_done_spy(&bar, &ViceMemoryMapBar::pinDragFinished);
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0x2600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x2000U });
        for (int i = 0; i < drag_spy.count(); ++i) {
            const uint16_t addr = drag_spy.at(i).at(1).value<uint16_t>();
            QCOMPARE(addr % 2048U, 0U);
            QVERIFY(addr <= 0xF800U);
        }

        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0xFF00U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xF800U });
        QVERIFY2(bar.toolTip().contains(QStringLiteral("$F800")), qPrintable(bar.toolTip()));

        // SR pin snaps to 1 KiB (max $FC00) when allowUnaligned() == false.
        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kScreenRam, 0x4600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x4400U });
        for (int i = 0; i < drag_spy.count(); ++i) {
            const uint16_t addr = drag_spy.at(i).at(1).value<uint16_t>();
            QCOMPARE(addr % 1024U, 0U);
            QVERIFY(addr <= 0xFC00U);
        }

        // Enabling allowUnaligned(true) permits 256-byte page snapping for CS.
        bar.setAllowUnaligned(true);
        QVERIFY(bar.allowUnaligned());
        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0x2600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x2600U });
    }

    // 3. Findings #3, #4, #6, #7, #8 end-to-end inside ImportVICEDialog on rambo.vsf.
    {
        ImportVICEDialog vdlg(nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
        vdlg.resize(1280, 860);
        vdlg.show();
        QApplication::processEvents();

        auto* const sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        auto* const bar = vdlg.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        auto* const tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        auto* const allow_unaligned = vdlg.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        auto* const toggle_sidebar_btn = vdlg.findChild<QPushButton*>(QStringLiteral("toggleSidebarButton"));
        auto* const cs_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const sp_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteBankAddrSpin"));
        auto* const sp_count = vdlg.findChild<QSpinBox*>(QStringLiteral("spriteCountSpin"));
        auto* const sp_list = vdlg.findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
        auto* const sp_ram_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("spriteSourceRamRadio"));
        auto* const map_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        auto* const map_w = vdlg.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
        auto* const map_h = vdlg.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
        auto* const scan_maps_btn = vdlg.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
        auto* const tiles_tab = vdlg.findChild<ViceTilesTab*>(QStringLiteral("viceTilesTab"));
        auto* const tile_table_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        auto* const tile_table_addr = vdlg.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        auto* const tile_w_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        auto* const tile_h_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        auto* const tile_count_spin = vdlg.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        auto* const tile_layout_combo = vdlg.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        auto* const tab2_hover = vdlg.findChild<QLabel*>(QStringLiteral("tab2HoverLabel"));
        auto* const tab2_canvas = vdlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab2Preview"));
        auto* const cs_disc_list = vdlg.findChild<QListWidget*>(QStringLiteral("charsetDiscoveryListWidget"));
        QVERIFY(sidebar && bar && tabs && allow_unaligned && toggle_sidebar_btn && cs_spin
            && sp_addr && sp_count && sp_list && sp_ram_radio && map_addr && map_w && map_h
            && scan_maps_btn && tiles_tab && tile_table_radio && tile_table_addr && tile_w_spin
            && tile_h_spin && tile_count_spin && tile_layout_combo && tab2_hover && tab2_canvas
            && cs_disc_list);

        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);

        // Finding #6: Tab 4 widget rows stay lazily empty while Tab 4 is hidden, even across
        // source changes; tab title stays exact, and opening Tab 4 builds rows lazily.
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(sp_list->count(), 0);
        sp_ram_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(tabs->tabText(3), QStringLiteral("Hardware Sprites (16)"));
        QCOMPARE(sp_list->count(), 0);

        // Finding #6 (accept without ever opening Tab 4): sprites & footer stay 100% exact.
        {
            ImportVICEDialog headless_sp_dlg(
                nullptr, nullptr, QString(), ViceImportLaunchMode::kStandard, nullptr, rambo_path);
            auto* const h_tabs = headless_sp_dlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
            auto* const h_sp_list = headless_sp_dlg.findChild<QListWidget*>(QStringLiteral("spriteListWidget"));
            auto* const h_sp_ram = headless_sp_dlg.findChild<QRadioButton*>(QStringLiteral("spriteSourceRamRadio"));
            auto* const h_sp_check = headless_sp_dlg.findChild<QCheckBox*>(QStringLiteral("footerSpritesCheck"));
            QVERIFY(h_tabs && h_sp_list && h_sp_ram && h_sp_check);
            QCOMPARE(h_tabs->currentIndex(), 0);
            h_sp_ram->setChecked(true);
            h_sp_check->setChecked(true);
            QApplication::processEvents();
            QCOMPARE(h_sp_list->count(), 0);
            headless_sp_dlg.accept();
            std::unique_ptr<State> finalized = headless_sp_dlg.takeImportedState();
            QVERIFY(finalized != nullptr);
            QCOMPARE(finalized->spriteBank().sprites.size(), size_t { 16U });
        }

        // Finding #6 (sidebar hidden deferral): hide sidebar, change charset, re-show sidebar -> thumbnails flush cleanly.
        toggle_sidebar_btn->click();
        QApplication::processEvents();
        QVERIFY(!sidebar->isVisible());
        cs_spin->setValue(0xD000);
        QApplication::processEvents();
        toggle_sidebar_btn->click();
        QApplication::processEvents();
        QVERIFY(sidebar->isVisible());
        QVERIFY(cs_disc_list->count() >= 1);
        QVERIFY(!cs_disc_list->item(0)->icon().isNull());

        // Finding #4 (dialog sync): allowUnalignedCheck keeps bar->allowUnaligned() in sync.
        QVERIFY(!bar->allowUnaligned());
        allow_unaligned->setChecked(true);
        QApplication::processEvents();
        QVERIFY(bar->allowUnaligned());
        allow_unaligned->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!bar->allowUnaligned());

        // Finding #3: Clicking $5600 SpriteBank band on Rambo applies discovered $5440 + 135 sprites.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x5600U));
        QCOMPARE(tabs->currentIndex(), 3);
        QCOMPARE(sp_addr->value(), 0x5440);
        QCOMPARE(sp_count->value(), 135);
        QCOMPARE(sp_list->count(), 135);

        // Finding #3: Clicking $E100 MapData band on Rambo applies discovered $E000 + 16x238 dimensions.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xE100U));
        QCOMPARE(tabs->currentIndex(), 2);
        QCOMPARE(map_addr->value(), 0xE000);
        QCOMPARE(map_w->value(), 16);
        QCOMPARE(map_h->value(), 238);

        // Finding #7: Clicking Scan Maps on Tab 3 in Standard mode (max_tile_index = 255)
        // excludes Pass-A charsets ($D000/$7800) and Rambo's sprite bank ($5440..$7600).
        scan_maps_btn->click();
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isScanning(), 5000);
        for (const vchar64::vice::MapDiscovery& disc : sidebar->mapDiscoveries()) {
            const uint32_t disc_start = static_cast<uint32_t>(disc.address);
            const uint32_t disc_end = disc_start + static_cast<uint32_t>(std::max(1, disc.byteLength));
            QVERIFY(disc_end <= 0x5440U || disc_start >= 0x7600U);
            QVERIFY(disc_end <= 0xD000U || disc_start >= 0xD800U);
            QVERIFY(disc_end <= 0x7800U || disc_start >= 0x8000U);
        }

        // Finding #8: Planar vs Interleaved tile table addresses on highlight and hover.
        tabs->setCurrentIndex(1);
        tile_table_radio->setChecked(true);
        tile_table_addr->setValue(0x3000);
        tile_w_spin->setValue(2);
        tile_h_spin->setValue(2);
        tile_count_spin->setValue(64);
        tile_layout_combo->setCurrentIndex(0); // Interleaved Row-Major
        QApplication::processEvents();

        tiles_tab->highlightTileIndex(1);
        QVERIFY2(tab2_hover->text().contains(QStringLiteral("$3004")), qPrintable(tab2_hover->text()));
        QVERIFY2(!tab2_hover->text().contains(QStringLiteral("plane 0")), qPrintable(tab2_hover->text()));

        tile_layout_combo->setCurrentIndex(3); // Planar (CharPad)
        QApplication::processEvents();
        tiles_tab->highlightTileIndex(1);
        QVERIFY2(tab2_hover->text().contains(QStringLiteral("$3001")), qPrintable(tab2_hover->text()));
        QVERIFY2(tab2_hover->text().contains(QStringLiteral("plane 0")), qPrintable(tab2_hover->text()));
        QVERIFY2(!tab2_hover->text().contains(QStringLiteral("$3004")), qPrintable(tab2_hover->text()));

        emit tab2_canvas->hoveredCellChanged(QPoint(1, 0));
        QApplication::processEvents();
        QVERIFY2(tab2_hover->text().contains(QStringLiteral("$3001")), qPrintable(tab2_hover->text()));
        QVERIFY2(tab2_hover->text().contains(QStringLiteral("plane 0")), qPrintable(tab2_hover->text()));
    }

    // 4. Finding #5: ViceViewportCanvas::renderedCharsetImage() single-pass lookup
    //    under FOREGROUND_COLOR_PER_TILE + Arbitrary layout, plus cache hit on hover
    //    and invalidation on refreshContent() and Palette::setActivePalette().
    {
        const int saved_palette = Palette::activePalette();
        const auto restore_palette = qScopeGuard([saved_palette]() {
            Palette::setActivePalette(saved_palette);
        });
        Palette::setActivePalette(Palette::PEPTO);

        State st;
        st.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        st.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        st.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        // Fill chars 0..255 with solid 0xFF pixels so every pixel equals the resolved FG color.
        State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0xFFU);
        st.setCharsetBytes(charset.data(), charset.size());

        // Create 512 2x2 Arbitrary tiles where char #5 first appears in tile #300 (color 2),
        // char #17 first appears in tile #450 (color 5), and char #200 is unreferenced (fallback tile 0 = color 1).
        constexpr int kNumTiles = 512;
        std::vector<uint16_t> tile_table(static_cast<size_t>(kNumTiles) * 4U, 0U);
        tile_table[300U * 4U + 3U] = 5U;
        tile_table[450U * 4U + 1U] = 17U;
        QVERIFY(st.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, kNumTiles },
            std::move(tile_table)));

        std::vector<uint8_t> tile_colors(static_cast<size_t>(kNumTiles), 1U);
        tile_colors[0] = 1U;
        tile_colors[300] = 2U;
        tile_colors[450] = 5U;
        st.setTileColorsDirect(tile_colors.data(), tile_colors.size());

        ViceViewportCanvas canvas;
        canvas.setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
        canvas.setSource(&st, nullptr);
        canvas.resize(256, 256);
        canvas.show();
        QApplication::processEvents();

        const QImage img1 = canvas.renderedCharsetImage();
        QCOMPARE(img1.size(), QSize(128, 128));
        // Char #5 -> (col 5, row 0) = px (40, 0) -> tile #300 color 2.
        QCOMPARE(img1.pixelColor(5 * 8, 0), Palette::getColor(2));
        // Char #17 -> (col 1, row 1) = px (8, 8) -> tile #450 color 5.
        QCOMPARE(img1.pixelColor(1 * 8, 1 * 8), Palette::getColor(5));
        // Char #200 -> (col 8, row 12) = px (64, 96) -> unreferenced fallback tile #0 color 1.
        QCOMPARE(img1.pixelColor(8 * 8, 12 * 8), Palette::getColor(1));

        // Mouse hover + repaint hits cached 128x128 QImage with zero re-rasterization.
        const qint64 cached_key = img1.cacheKey();
        const QPoint hover_pt = canvas.widgetCenterForCell(QPoint(5, 0)).toPoint();
        QMouseEvent hover_ev(
            QEvent::MouseMove, QPointF(hover_pt), canvas.mapToGlobal(QPointF(hover_pt)),
            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &hover_ev);
        QVERIFY(!canvas.grab().isNull());
        QCOMPARE(canvas.renderedCharsetImage().cacheKey(), cached_key);

        // refreshContent() invalidates the cache cleanly.
        canvas.refreshContent();
        const QImage img_refreshed = canvas.renderedCharsetImage();
        QVERIFY(img_refreshed.cacheKey() != cached_key);

        // Switching global Palette::activePalette() invalidates automatically without refreshContent().
        const qint64 pepto_key = img_refreshed.cacheKey();
        Palette::setActivePalette(Palette::GRAYSCALE);
        const QImage img_gray = canvas.renderedCharsetImage();
        QVERIFY(img_gray.cacheKey() != pepto_key);
        QCOMPARE(img_gray.pixelColor(5 * 8, 0), Palette::getColor(2));
    }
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

    // Shot 11: 2-column VICE Snapshot Studio (1280x860, loaded with a live C64 .vsf + active sprites + entities!)
    {
        ScopedVicePreferencesGuard shot_prefs_guard;
        Preferences::getInstance().setLastViceSnapshotPath(QString());
        Preferences::getInstance().setViceDialogGeometry(QByteArray());
        Preferences::getInstance().setViceSidebarVisible(true);

        QTemporaryDir vsf_tmp;
        QVERIFY(vsf_tmp.isValid());
        const QString vsf_path = vsf_tmp.filePath(QStringLiteral("demo_c64.vsf"));
        QVERIFY(WriteDemoViceSnapshot(vsf_path));
        ImportVICEDialog vdlg(
            win,
            open_commando,
            QStringLiteral("demo_commando_l1_complete.vchar64proj"),
            ViceImportLaunchMode::kStandard);
        vdlg.resize(1280, 860);
        vdlg.setFilepath(vsf_path);
        QCheckBox* const ent_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerEntitiesCheck"));
        auto* const v_sidebar = vdlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
        QVERIFY(ent_cb != nullptr);
        QVERIFY(v_sidebar != nullptr);
        ent_cb->setChecked(true);
        vdlg.show();
        QTRY_VERIFY_WITH_TIMEOUT(!v_sidebar->isScanning(), 5000);
        QApplication::processEvents();
        SaveScreenshotIfRequested(&vdlg, QStringLiteral("screenshot_vice_ripper.png"));

        // Shot 11b: Tab 4 (Hardware Sprites) switched to Incremental Project Merge (Sprites Append + Entities).
        QTabWidget* const vice_tabs = vdlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
        QRadioButton* const current_radio = vdlg.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QCheckBox* const cs_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const vic_cb = vdlg.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        QVERIFY(vice_tabs && current_radio && cs_cb && map_cb && vic_cb);
        vice_tabs->setCurrentIndex(3);
        current_radio->setChecked(true);
        cs_cb->setChecked(false);
        map_cb->setChecked(false);
        vic_cb->setChecked(false);
        ent_cb->setChecked(true);
        QApplication::processEvents();
        SaveScreenshotIfRequested(&vdlg, QStringLiteral("screenshot_vice_ripper_sprites.png"));

        // Shot 11c: Tab 3 (Map) on real tests/rambo.vsf using examples/rambo_gameplay.vchar64vice.json
        // at 1280x860 with populated Smart Discovery sidebar, 64 KiB Memory Map Bar, $1745 gameplay palette,
        // and non-destructive 16x119 crop overlay!
        const QString rambo_vsf_path = QStringLiteral(SOURCE_DIR "/tests/rambo.vsf");
        const QString rambo_recipe_path = QStringLiteral(SOURCE_DIR "/examples/rambo_gameplay.vchar64vice.json");
        if (QFileInfo::exists(rambo_vsf_path) && QFileInfo::exists(rambo_recipe_path)) {
            Preferences::getInstance().setViceDialogGeometry(QByteArray());
            Preferences::getInstance().setViceSidebarVisible(true);
            ImportVICEDialog rambo_dlg(
                win,
                open_commando,
                QStringLiteral("demo_commando_l1_complete.vchar64proj"),
                ViceImportLaunchMode::kStandard,
                nullptr,
                rambo_vsf_path);
            rambo_dlg.resize(1280, 860);
            rambo_dlg.show();
            auto* const r_sidebar = rambo_dlg.findChild<ViceDiscoverySidebar*>(QStringLiteral("viceDiscoverySidebar"));
            auto* const r_tabs = rambo_dlg.findChild<QTabWidget*>(QStringLiteral("viceTabWidget"));
            auto* const r_cands = rambo_dlg.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
            auto* const r_map_canvas = rambo_dlg.findChild<ViceViewportCanvas*>(QStringLiteral("tab3MapPreview"));
            if (r_sidebar && r_tabs && r_cands && r_map_canvas) {
                QTRY_VERIFY_WITH_TIMEOUT(!r_sidebar->isScanning(), 5000);
                QVERIFY(rambo_dlg.importRecipeFromFile(rambo_recipe_path));
                r_tabs->setCurrentIndex(2); // Map tab
                QTRY_VERIFY_WITH_TIMEOUT(!r_sidebar->isScanning() && r_cands->count() > 0, 5000);
                for (int r = 0; r < r_cands->count(); ++r) {
                    if (r_cands->item(r)->text() == QStringLiteral("$E000 (16x238)")) {
                        r_cands->setCurrentRow(r);
                        break;
                    }
                }
                // Frame the top of the cropped 16x119 world map (starting at tile row 119 -> y = 7616 px)
                // at crisp 0.75x zoom so the dimmed uncropped region, cyan crop boundary, and jungle tiles are all legible.
                r_map_canvas->setCameraState(ViewportCanvas::CameraState { 0.75, QPointF(512.0, 119.0 * 64.0 + 210.0) });
                QApplication::processEvents();
                SaveScreenshotIfRequested(&rambo_dlg, QStringLiteral("screenshot_vice_ripper_map.png"));
            }
        }

        // Save the full ripped project (including active VIC sprites + linked entities) as a demo example!
        QFile vsf_file(vsf_path);
        std::vector<uint8_t> ram(65536U, 0U);
        std::array<uint8_t, 1024> cram { };
        std::array<uint8_t, 64> vregs { };
        uint16_t cs_addr = 0x2000U;
        uint16_t sr_addr = 0x0400U;
        QVERIFY(vchar64::vice::ParseViceSnapshotToBuffers(vsf_file, ram.data(), &cs_addr, &sr_addr, cram.data(), vregs.data()).isOk());
        vchar64::vice::ViceRipConfig rip_cfg;
        rip_cfg.charsetOrBitmapAddress = cs_addr;
        rip_cfg.screenRamAddress = sr_addr;
        rip_cfg.colorRamAddress = -1;
        rip_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        rip_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        rip_cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
        rip_cfg.placeActiveSpritesAsEntities = true;
        State ripped_state;
        QVERIFY(vchar64::vice::RipFromViceSnapshot(ripped_state, ram.data(), cram.data(), vregs.data(), rip_cfg).isOk());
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
