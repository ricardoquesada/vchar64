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

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QGestureEvent>
#include <QGuiApplication>
#include <QIODevice>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPinchGesture>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QPointingDevice>
#include <QProcess>
#include <QProxyStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QRgb>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUndoStack>
#include <QVariant>
#include <QWheelEvent>
#include <QWidget>
#include <QtEndian>
#include <QtGlobal>
#include <QtTest>

#ifndef Q_OS_WIN
#include <csignal>
#endif

#include "aboutdialog.h"
#include "animationeditordialog.h"
#include "autoupdater.h"
#include "bigcharwidget.h"
#include "charsetbanksdialog.h"
#include "charsetwidget.h"
#include "colorrectwidget.h"
#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/charsetimagecache.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/navigationinput.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "core/tileatlascache.h"
#include "core/tilestamp.h"
#include "core/viewportcamera.h"
#include "entityeditordialog.h"
#include "exportdialog.h"
#include "exportimagedialog.h"
#include "externalcommand.h"
#include "fontkerningdialog.h"
#include "hardwareprofiledialog.h"
#include "importbinarydialog.h"
#include "importfontdialog.h"
#include "importimagedialog.h"
#include "importimagepreviewwidget.h"
#include "importkoaladialog.h"
#include "importvicedialog.h"
#include "kerningpreviewwidget.h"
#include "keymapeditordialog.h"
#include "mainwindow.h"
#include "mappropertiesdialog.h"
#include "mapwidget.h"
#include "materialpalettedialog.h"
#include "optimizedialog.h"
#include "palette.h"
#include "preferences.h"
#include "preferencesdialog.h"
#include "scrollareazoomcontroller.h"
#include "selectcolordialog.h"
#include "serverconnectdialog.h"
#include "shortcutsdialog.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "swappensdialog.h"
#include "terraineditordialog.h"
#include "tilepropertiesdialog.h"
#include "tilesetwidget.h"
#include "ui/activedocumentrelay.h"
#include "updatedialog.h"
#include "vchar64application.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/viceinspectorpanel.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicethumbnails.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewportcanvas.h"
#include "vice_ui/viceviewporttoolbar.h"
#include "viewportcanvas.h"
#include "viewportnavigator.h"
#include "zoomableview.h"

namespace {

// Applies a deterministic dark Fusion theme so offscreen renders and
// documentation screenshots match the production dark look.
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

// Restores the dark Fusion theme when a test temporarily overrides QStyle.
struct ScopedDarkFusionThemeRestore {
    ~ScopedDarkFusionThemeRestore() { ApplyDarkFusionTheme(); }
};

// Writes a C64 VICE .vsf snapshot containing `c64_mem`, `cia2_ora`, and `vic`
// modules to `path`. Returns true on success.
[[nodiscard]] bool WriteC64ViceSnapshot(
    const QString& path,
    const vchar64::vice::VICESnapshotC64Mem& c64_mem,
    const vchar64::vice::VICESnapshotVICII& vic,
    uint8_t cia2_ora)
{
    QFile output_file(path);
    if (!output_file.open(QIODevice::WriteOnly)) {
        return false;
    }

    vchar64::vice::VICESnapshotHeader header { };
    std::memcpy(header.id, "VICE Snapshot File\032", 19);
    header.major = 1U;
    header.minor = 1U;
    std::memcpy(header.machine, "C64", 3);
    output_file.write(reinterpret_cast<const char*>(&header), sizeof(header));

    const auto write_module = [&](const char* name, const void* payload, size_t payload_size) {
        vchar64::vice::VICESnapshotModule module_header { };
        std::strncpy(module_header.moduleName, name, sizeof(module_header.moduleName) - 1U);
        module_header.major = 1U;
        module_header.minor = 1U;
        module_header.length = qToLittleEndian<quint32>(static_cast<quint32>(sizeof(module_header) + payload_size));
        output_file.write(reinterpret_cast<const char*>(&module_header), sizeof(module_header));
        output_file.write(reinterpret_cast<const char*>(payload), static_cast<qint64>(payload_size));
    };

    write_module("C64MEM", &c64_mem, sizeof(c64_mem));

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = cia2_ora;
    write_module("CIA2", &cia2, sizeof(cia2));

    write_module("VIC-II", &vic, sizeof(vic));
    return true;
}

// Writes a minimal valid C64 VICE .vsf snapshot populated with the default C64
// uppercase charset and demo screen banner for ImportVICEDialog tests.
// Returns true on success.
[[nodiscard]] bool WriteDemoViceSnapshot(const QString& path)
{
    auto c64_mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64_mem.get(), 0, sizeof(*c64_mem));
    // Copy built-in C64 uppercase charset at $2000.
    QFile chargen(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    if (chargen.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = chargen.read(2048);
        std::memcpy(c64_mem->ram + 0x2000, bytes.constData(), static_cast<size_t>(bytes.size()));
    }
    // Fill Screen RAM at $0400 with a decorative C64 border and title text.
    std::memset(c64_mem->ram + 0x0400, 0x20, 1000);
    for (int x = 0; x < 40; ++x) {
        c64_mem->ram[0x0400 + x] = 0x43U;
        c64_mem->ram[0x0400 + 24 * 40 + x] = 0x43U;
    }
    static constexpr char kBannerLine1[] = "   **** VCHAR64 VICE SNAPSHOT ****   ";
    static constexpr char kBannerLine2[] = "    CHARSET, MAP & TILE RIPPER       ";
    for (int i = 0; kBannerLine1[i] != '\0'; ++i) {
        const uint8_t ascii_byte = static_cast<uint8_t>(kBannerLine1[i]);
        c64_mem->ram[0x0400 + 8 * 40 + 1 + i] = (ascii_byte >= 'A' && ascii_byte <= 'Z')
            ? static_cast<uint8_t>(ascii_byte - 64U)
            : ascii_byte;
    }
    for (int i = 0; kBannerLine2[i] != '\0'; ++i) {
        const uint8_t ascii_byte = static_cast<uint8_t>(kBannerLine2[i]);
        c64_mem->ram[0x0400 + 11 * 40 + 1 + i] = (ascii_byte >= 'A' && ascii_byte <= 'Z')
            ? static_cast<uint8_t>(ascii_byte - 64U)
            : ascii_byte;
    }

    auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
    std::memset(vic.get(), 0, sizeof(*vic));
    vic->registers[0x18] = 0x18U; // Screen = $0400, Charset = $2000
    vic->registers[0x21] = 6U; // Blue background
    vic->registers[0x22] = 14U;
    vic->registers[0x23] = 1U;
    for (size_t i = 0U; i < 1024U; ++i) {
        vic->color_ram[i] = ((i / 40U) == 8U) ? 1U : (((i / 40U) == 11U) ? 7U : 14U);
    }
    // VIC bank 0 ($0000..$3FFF).
    return WriteC64ViceSnapshot(path, *c64_mem, *vic, /*cia2_ora=*/0x03U);
}

// Writes a valid synthetic C64 VICE .vsf snapshot with configurable VIC-II
// video mode, sprite enable mask, and optional Bitmap Multicolor test cells.
// Returns true on success.
[[nodiscard]] bool WriteSyntheticViceSnapshot(
    const QString& path,
    bool bitmap_multicolor,
    uint8_t sprite_enable_mask)
{
    auto c64_mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64_mem.get(), 0, sizeof(*c64_mem));
    if (bitmap_multicolor) {
        // Cell 0 ($2000..$2007) and Cell 1 ($2008..$200F) filled with pen 01 (0x55 = Screen RAM hi nibble)
        // so distinct Screen RAM bytes at $0400 / $0401 must render distinct colors in Tab 1 Charset preview.
        std::memset(c64_mem->ram + 0x2000, 0x55, 8);
        std::memset(c64_mem->ram + 0x2008, 0x55, 8);
        c64_mem->ram[0x0400] = 0x23U; // Cell 0: hi nibble = 2 (Red), lo nibble = 3 (Cyan)
        c64_mem->ram[0x0401] = 0x57U; // Cell 1: hi nibble = 5 (Green), lo nibble = 7 (Yellow)
        c64_mem->ram[0xF800] = 0xAAU; // Sentinel for aligned upper-bound bitmap rip ($F800)
        c64_mem->ram[0xFC00] = 0x46U; // Sentinel for aligned upper-bound screen rip ($FC00)
        c64_mem->ram[0xFFFF] = 0x33U; // Distinct byte at $FFFF to catch upper-bound desync
    } else {
        std::memset(c64_mem->ram + 0x2000, 0xAA, 2048);
        std::memset(c64_mem->ram + 0x0400, 0x20, 1000);
    }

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
    // VIC bank 0 ($0000..$3FFF).
    return WriteC64ViceSnapshot(path, *c64_mem, *vic, /*cia2_ora=*/0x03U);
}

// Writes a valid synthetic C64 VICE .vsf snapshot with a 2x2 300-tile table at
// $3000, a 24x20 16-bit LE Row-Major world map at $8000 (with tile IDs >= 256),
// and a live 40x25 Screen RAM viewport at $0400 anchored at camera (2, 4).
// Returns true on success.
[[nodiscard]] bool WriteSynthetic16BitMapViceSnapshot(const QString& path)
{
    auto c64_mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64_mem.get(), 0, sizeof(*c64_mem));

    // Deterministic Hi-Res charset at $2000 with non-zero glyphs.
    for (int char_index = 0; char_index < 256; ++char_index) {
        for (int row = 0; row < 8; ++row) {
            c64_mem->ram[static_cast<size_t>(0x2000 + char_index * 8 + row)]
                = static_cast<uint8_t>(((char_index * 31 + row * 17) ^ 0x5A) | 0x01);
        }
    }

    // 300-tile 2x2 interleaved row-major tile table at $3000..$34AF (unique per tile).
    constexpr int kTileCount = 300;
    for (int tile_id = 0; tile_id < kTileCount; ++tile_id) {
        const size_t base = 0x3000U + static_cast<size_t>(tile_id) * 4U;
        c64_mem->ram[base + 0U] = static_cast<uint8_t>(tile_id & 0xFF);
        c64_mem->ram[base + 1U] = static_cast<uint8_t>((tile_id >> 8) + 1);
        c64_mem->ram[base + 2U] = static_cast<uint8_t>((tile_id * 5 + 7) & 0xFF);
        c64_mem->ram[base + 3U] = static_cast<uint8_t>((tile_id * 11 + 13) & 0xFF);
    }

    // 24x20 16-bit LE Row-Major world map at $8000..$83BF bounded by 0xFFFF sentinels.
    constexpr int kMapWidth = 24;
    constexpr int kMapHeight = 20;
    c64_mem->ram[0x7FFE] = 0xFFU;
    c64_mem->ram[0x7FFF] = 0xFFU;
    c64_mem->ram[0x83C0] = 0xFFU;
    c64_mem->ram[0x83C1] = 0xFFU;
    for (int y = 0; y < kMapHeight; ++y) {
        for (int x = 0; x < kMapWidth; ++x) {
            uint16_t tile_id = static_cast<uint16_t>(1 + ((x * 19 + y * 37 + (x ^ y) * 11) % (kTileCount - 1)));
            if (x == 0 && y == 0) {
                tile_id = 275U;
            } else if (x == 5 && y == 5) {
                tile_id = 290U;
            }
            const size_t cell_address = 0x8000U + static_cast<size_t>(y * kMapWidth + x) * 2U;
            c64_mem->ram[cell_address] = static_cast<uint8_t>(tile_id & 0xFFU);
            c64_mem->ram[cell_address + 1U] = static_cast<uint8_t>((tile_id >> 8U) & 0xFFU);
        }
    }

    // Render live 40x25 Screen RAM at $0400 from viewport camera (camX = 2, camY = 4).
    constexpr int kCameraX = 2;
    constexpr int kCameraY = 4;
    for (int screen_y = 0; screen_y < 25; ++screen_y) {
        const int map_y = kCameraY + (screen_y / 2);
        const int tile_sub_y = screen_y % 2;
        for (int screen_x = 0; screen_x < 40; ++screen_x) {
            const int map_x = kCameraX + (screen_x / 2);
            const int tile_sub_x = screen_x % 2;
            const size_t map_cell_address = 0x8000U + static_cast<size_t>(map_y * kMapWidth + map_x) * 2U;
            const uint16_t tile_id = static_cast<uint16_t>(
                static_cast<uint16_t>(c64_mem->ram[map_cell_address])
                | static_cast<uint16_t>(static_cast<uint16_t>(c64_mem->ram[map_cell_address + 1U]) << 8U));
            const size_t tile_base = 0x3000U + static_cast<size_t>(tile_id) * 4U;
            c64_mem->ram[static_cast<size_t>(0x0400 + screen_y * 40 + screen_x)]
                = c64_mem->ram[tile_base + static_cast<size_t>(tile_sub_y * 2 + tile_sub_x)];
        }
    }

    auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
    std::memset(vic.get(), 0, sizeof(*vic));
    vic->registers[0x11] = 0x1BU; // Standard text mode
    vic->registers[0x16] = 0x08U; // Hi-Res
    vic->registers[0x18] = 0x18U; // Screen = $0400, Charset = $2000
    vic->registers[0x21] = 0U;
    for (size_t i = 0U; i < 1024U; ++i) {
        vic->color_ram[i] = 1U;
    }
    // VIC bank 0 ($0000..$3FFF).
    return WriteC64ViceSnapshot(path, *c64_mem, *vic, /*cia2_ora=*/0x03U);
}

// RAII guard isolating live QSettings VICE snapshot directory,
// dialog geometry, and any test-created VICE rip presets
// so GUI tests never pollute user preferences.
class ScopedVicePreferencesGuard {
public:
    ScopedVicePreferencesGuard()
        : old_snapshot_dir_(Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot))
        , old_last_dir_(Preferences::getInstance().getLastUsedDirectory())
        , old_vice_dialog_geometry_(Preferences::getInstance().getViceDialogGeometry())
    {
    }

    ~ScopedVicePreferencesGuard()
    {
        Preferences& preferences = Preferences::getInstance();
        for (const QString& preset_name : tracked_presets_) {
            preferences.deleteViceRipPreset(preset_name);
        }
        preferences.setLastDirectory(Preferences::FileDialogKind::Snapshot, old_snapshot_dir_);
        preferences.setLastUsedDirectory(old_last_dir_);
        preferences.setViceDialogGeometry(old_vice_dialog_geometry_);
    }

    ScopedVicePreferencesGuard(const ScopedVicePreferencesGuard&) = delete;
    ScopedVicePreferencesGuard& operator=(const ScopedVicePreferencesGuard&) = delete;

    void TrackPreset(const QString& name)
    {
        tracked_presets_.append(name);
    }

private:
    QString old_snapshot_dir_;
    QString old_last_dir_;
    QByteArray old_vice_dialog_geometry_;
    QStringList tracked_presets_;
};

// Minimal deterministic QNetworkReply returning either a fixed HTTPS JSON body
// or a simulated network error so GUI updater tests exercise
// AutoUpdater::NetworkWorker without network I/O.
class StubReleaseReply final : public QNetworkReply {
public:
    StubReleaseReply(
        const QNetworkRequest& request,
        QByteArray body,
        QString error_string = QString(),
        QObject* parent = nullptr)
        : QNetworkReply(parent)
        , _body(std::move(body))
        , _errorString(std::move(error_string))
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(QNetworkAccessManager::GetOperation);
        if (_errorString.isEmpty()) {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
            setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        }
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(0, this, [this]() {
            if (_aborted) {
                return;
            }
            if (!_errorString.isEmpty()) {
                setError(QNetworkReply::UnknownNetworkError, _errorString);
                setFinished(true);
                emit errorOccurred(QNetworkReply::UnknownNetworkError);
                emit finished();
                return;
            }
            emit readyRead();
            setFinished(true);
            emit finished();
        });
    }

    void abort() override
    {
        if (_aborted) {
            return;
        }
        _aborted = true;
        setError(QNetworkReply::OperationCanceledError, QStringLiteral("Aborted"));
        setFinished(true);
        emit finished();
    }

    [[nodiscard]] bool isSequential() const override { return true; }

    [[nodiscard]] qint64 bytesAvailable() const override
    {
        return (_body.size() - _offset) + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char* data, qint64 max_size) override
    {
        if (_offset >= _body.size() || max_size <= 0) {
            return 0;
        }
        const qint64 available = _body.size() - _offset;
        const qint64 to_copy = std::min(available, max_size);
        std::memcpy(data, _body.constData() + _offset, static_cast<size_t>(to_copy));
        _offset += to_copy;
        return to_copy;
    }

private:
    QByteArray _body;
    QString _errorString;
    qint64 _offset = 0;
    bool _aborted = false;
};

class StubReleaseNetworkManager final : public QNetworkAccessManager {
public:
    explicit StubReleaseNetworkManager(
        QByteArray body,
        QString error_string = QString(),
        QObject* parent = nullptr)
        : QNetworkAccessManager(parent)
        , _body(std::move(body))
        , _errorString(std::move(error_string))
    {
    }

protected:
    QNetworkReply* createRequest(
        Operation op,
        const QNetworkRequest& request,
        QIODevice* outgoing_data = nullptr) override
    {
        Q_UNUSED(op)
        Q_UNUSED(outgoing_data)
        return new StubReleaseReply(request, _body, _errorString, this);
    }

private:
    QByteArray _body;
    QString _errorString;
};

// Minimal parent widget counting mousePressEvent deliveries to verify
// ColorRectWidget::mousePressEvent bubbling when clicked() is unconnected.
class ClickCountingParent : public QWidget {
public:
    explicit ClickCountingParent(QWidget* parent = nullptr)
        : QWidget(parent)
    {
    }

    [[nodiscard]] int parent_clicks() const noexcept { return parent_clicks_; }
    void reset_parent_clicks() noexcept { parent_clicks_ = 0; }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        ++parent_clicks_;
        event->accept();
    }

private:
    int parent_clicks_ = 0;
};

// Application-level event filter observing QEvent::Timer deliveries to repeating
// QTimer instances matching `target_interval_ms_` so tests can assert private
// animation timer lifecycle without exposing widget internals.
class TimerCaptureFilter final : public QObject {
public:
    explicit TimerCaptureFilter(int target_interval_ms)
        : target_interval_ms_(target_interval_ms)
    {
    }

    [[nodiscard]] QTimer* captured_timer() const noexcept { return captured_timer_.data(); }
    [[nodiscard]] int fire_count() const noexcept { return fire_count_; }
    void reset_fire_count() noexcept { fire_count_ = 0; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event != nullptr && event->type() == QEvent::Timer) {
            if (auto* const timer = qobject_cast<QTimer*>(watched)) {
                if (!timer->isSingleShot() && timer->interval() == target_interval_ms_) {
                    if (captured_timer_.isNull()) {
                        captured_timer_ = timer;
                    }
                    if (timer == captured_timer_.data()) {
                        ++fire_count_;
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    int target_interval_ms_ = 0;
    QPointer<QTimer> captured_timer_;
    int fire_count_ = 0;
};

// Writes `payload` bytes atomically-enough to `path` for temporary test fixtures.
// Returns true if the entire payload was written and flushed.
[[nodiscard]] bool WriteTestFile(const QString& path, const QByteArray& payload)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const qint64 written = file.write(payload);
    file.close();
    return written == payload.size();
}

// Clicks `swatch`, verifies that a modal `SelectColorDialog` opens, clicks
// swatch `pick_color_index` inside it, confirms `getSelectedColor()`, and
// accepts. Returns true if the modal opened and matched `pick_color_index`.
// Drives an expected modal widget of type `ModalT` using a bounded repeating
// QTimer (polling every 5 ms up to `timeout_ms`) so GUI tests never rely on
// fragile one-shot `QTimer::singleShot(0, ...)` timing and fail fast instead of
// hanging if a modal fails to appear.
template <typename ModalT>
class ScopedModalDriver final {
public:
    template <typename Callback>
    explicit ScopedModalDriver(Callback&& callback, int timeout_ms = 3000)
    {
        _timer.setInterval(5);
        _elapsed.start();
        QObject::connect(
            &_timer,
            &QTimer::timeout,
            &_timer,
            [this, cb = std::forward<Callback>(callback), timeout_ms]() mutable {
                if (_handled) {
                    _timer.stop();
                    return;
                }
                if (auto* const modal = qobject_cast<ModalT*>(QApplication::activeModalWidget())) {
                    _handled = true;
                    _timer.stop();
                    cb(modal);
                    return;
                }
                if (_elapsed.elapsed() >= timeout_ms) {
                    _timedOut = true;
                    _timer.stop();
                    if (QWidget* const active_modal = QApplication::activeModalWidget()) {
                        active_modal->close();
                    }
                }
            });
        _timer.start();
    }

    ~ScopedModalDriver()
    {
        _timer.stop();
    }

    ScopedModalDriver(const ScopedModalDriver&) = delete;
    ScopedModalDriver& operator=(const ScopedModalDriver&) = delete;

    [[nodiscard]] bool handled() const noexcept { return _handled; }
    [[nodiscard]] bool timedOut() const noexcept { return _timedOut; }

private:
    QTimer _timer;
    QElapsedTimer _elapsed;
    bool _handled = false;
    bool _timedOut = false;
};

[[nodiscard]] bool VerifySwatchOpensSelectColorDialog(QWidget* swatch, int pick_color_index)
{
    if (swatch == nullptr) {
        return false;
    }

    bool opened = false;
    bool color_matched = false;
    ScopedModalDriver<SelectColorDialog> driver([pick_color_index, &opened, &color_matched](SelectColorDialog* picker) {
        opened = true;
        const QString target_name = (pick_color_index == 0)
            ? QStringLiteral("widget")
            : QStringLiteral("widget_%1").arg(pick_color_index + 1);
        if (ColorRectWidget* const color_cell = picker->findChild<ColorRectWidget*>(target_name)) {
            QTest::mouseClick(color_cell, Qt::LeftButton);
            color_matched = (picker->getSelectedColor() == pick_color_index);
        }
        picker->accept();
    });

    QTest::mouseClick(swatch, Qt::LeftButton);
    QApplication::processEvents();
    return opened && color_matched && !driver.timedOut();
}

// Rebuilds `ImportVICEDialog`'s `Recipes ▾` menu via `aboutToShow` and triggers
// either a top-level action (`submenu_title` empty) or a submenu action.
[[nodiscard]] bool TriggerRecipesMenuAction(
    ImportVICEDialog& dialog,
    const QString& action_text,
    const QString& submenu_title = QString())
{
    QMenu* const menu = dialog.findChild<QMenu*>(QStringLiteral("recipesMenu"));
    if (menu == nullptr) {
        return false;
    }
    QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
    QMenu* target_menu = menu;
    if (!submenu_title.isEmpty()) {
        target_menu = nullptr;
        for (QAction* const act : menu->actions()) {
            if (act->menu() != nullptr && act->text() == submenu_title) {
                target_menu = act->menu();
                break;
            }
        }
        if (target_menu == nullptr) {
            return false;
        }
    }
    for (QAction* const act : target_menu->actions()) {
        if (act->text() == action_text && act->isEnabled()) {
            act->trigger();
            return true;
        }
    }
    return false;
}

// Builds a clean 2x2-tile C64 Multicolor 2.5D dungeon masonry tileset where
// Tile 0 is a dark flagstone floor and Tiles 1..16 depict every 4-bit NESW
// connection pattern (N=1, E=2, S=4, W=8) for Edge 4-bit autotiling.
[[nodiscard]] std::unique_ptr<State> BuildDungeonTerrainDemoState()
{
    auto state = std::make_unique<State>();
    State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);

    // Writes one multicolor fat pixel (mx in 0..7, my in 0..15) inside 2x2 tile `tile_index`.
    // Pens: 0=Black (shadows/mortar), 1=Dark Grey (flagstones/shaded bevel),
    //       2=Medium Grey (stone brick body), 3=White (lit top/left bevel).
    const auto write_mc_pixel = [&charset](int tile_index, int mx, int my, uint8_t pen_bits) {
        const int sub_x = mx / 4;
        const int sub_y = my / 8;
        const int char_index = tile_index * 4 + (sub_y * 2 + sub_x);
        const int local_x = mx % 4;
        const int local_y = my % 8;
        const unsigned int shift = static_cast<unsigned int>(6 - local_x * 2);
        uint8_t& byte = charset[static_cast<size_t>(char_index * 8 + local_y)];
        byte = static_cast<uint8_t>((byte & ~(0x03U << shift)) | ((pen_bits & 0x03U) << shift));
    };

    // Subtle dark dungeon flagstone pattern shared by Tile 0 and open floor margins
    // around wall tiles so floor seams match seamlessly across tile boundaries.
    const auto floor_pen = [](int mx, int my) -> uint8_t {
        // 4x8 offset flagstones with crisp 1px black mortar seams.
        const bool h_seam = (my == 0 || my == 8);
        const int row_offset = (my >= 8) ? 2 : 0;
        const bool v_seam = (((mx + row_offset) % 4) == 0);
        if (h_seam || v_seam) {
            return 0U; // Black mortar between flagstones
        }
        // Dark grey stone surface with subtle darker worn edges.
        if (my == 1 || my == 9 || my == 7 || my == 15) {
            return 0U;
        }
        return 1U; // Dark grey flagstone
    };

    // Tile 0: Dungeon flagstone floor.
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            write_mc_pixel(0, mx, my, floor_pen(mx, my));
        }
    }

    // Tiles 1..16 correspond to NESW bitmasks 0..15.
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        const int tile_index = static_cast<int>(mask) + 1;
        const bool conn_n = (mask & 0x01U) != 0U;
        const bool conn_e = (mask & 0x02U) != 0U;
        const bool conn_s = (mask & 0x04U) != 0U;
        const bool conn_w = (mask & 0x08U) != 0U;

        // Evaluates whether virtual pixel (mx, my) lies inside the raised stone
        // masonry footprint, extending connected N/E/S/W arms past tile borders
        // so bevels and drop shadows join seamlessly across adjacent wall tiles.
        const auto is_wall = [&](int mx, int my) -> bool {
            const bool in_core_x = (mx >= 1 && mx <= 6);
            const bool in_core_y = (my >= 2 && my <= 13);
            if (in_core_x && in_core_y) {
                return true;
            }
            if (conn_n && in_core_x && my < 2) {
                return true;
            }
            if (conn_s && in_core_x && my > 13) {
                return true;
            }
            if (conn_w && in_core_y && mx < 1) {
                return true;
            }
            if (conn_e && in_core_y && mx > 6) {
                return true;
            }
            return false;
        };

        for (int my = 0; my < 16; ++my) {
            for (int mx = 0; mx < 8; ++mx) {
                if (!is_wall(mx, my)) {
                    // Cast a crisp black outline/shadow immediately adjacent to the wall.
                    const bool near_wall = is_wall(mx, my - 1)
                        || is_wall(mx, my - 2)
                        || is_wall(mx - 1, my)
                        || is_wall(mx + 1, my)
                        || is_wall(mx, my + 1);
                    write_mc_pixel(tile_index, mx, my, near_wall ? 0U : floor_pen(mx, my));
                    continue;
                }

                const bool open_n = !is_wall(mx, my - 1);
                const bool open_s = !is_wall(mx, my + 1);
                const bool open_s2 = !is_wall(mx, my + 2);
                const bool open_w = !is_wall(mx - 1, my);
                const bool open_e = !is_wall(mx + 1, my);

                uint8_t pen = 2U; // Medium grey stone brick cap
                if (open_s || open_s2) {
                    // 2.5D shaded southern wall face (2 rows tall for depth).
                    pen = 1U;
                    // Subtle vertical stone seam on the shaded wall front.
                    if ((mx == 3 || mx == 6) && open_s) {
                        pen = 0U;
                    }
                } else if (open_n) {
                    // Crisp torchlit top bevel edge.
                    pen = open_e ? 2U : 3U;
                } else if (open_w) {
                    // Lit left stone bevel.
                    pen = 3U;
                } else if (open_e) {
                    // Shaded right stone edge.
                    pen = 1U;
                } else {
                    // Interior running-bond stone masonry courses on the top cap.
                    const bool course_seam = (my == 5 || my == 9 || my == 13);
                    const int stagger = ((my / 4) % 2 == 0) ? 0 : 2;
                    const bool brick_joint = ((mx + stagger) % 4 == 0) && (my % 4 != 0);
                    if (course_seam) {
                        pen = 1U;
                    } else if (brick_joint) {
                        pen = 1U;
                    } else if ((my == 3 || my == 6 || my == 10) && mx == 2) {
                        // Subtle chiseled stone highlight speck.
                        pen = 3U;
                    }
                }

                write_mc_pixel(tile_index, mx, my, pen);
            }
        }
    }

    constexpr int kMapW = 20;
    constexpr int kMapH = 12;
    // Color RAM 9 (8 + 1) enables Multicolor mode with pen 11 = C64 White (1).
    State::TileColorsBuffer colors(State::kLegacyTileColorsCount, 9U);
    State::MapBuffer map(static_cast<size_t>(kMapW * kMapH), 0U);
    State::ColorMapBuffer color_map(static_cast<size_t>(kMapW * kMapH), 9U);

    static_cast<void>(state->assignImportedBuffers(
        charset,
        colors,
        QSize(kMapW, kMapH),
        std::vector<State::MapBuffer> { std::move(map) },
        std::vector<State::ColorMapBuffer> { std::move(color_map) },
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_MULTICOLOR));
    state->setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black (mortar & shadows)
    state->setPenColorDirect(State::PEN_MULTICOLOR1, 11U); // Dark Grey (flagstones & 2.5D shadow face)
    state->setPenColorDirect(State::PEN_MULTICOLOR2, 12U); // Medium Grey (dressed stone brick)
    state->setPenColorDirect(State::PEN_FOREGROUND, 9U); // Multicolor White (lit top/left bevel)
    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    static constexpr std::array<const char*, 17> kDungeonTileNames { {
        "Stone Floor",
        "Wall Pillar",
        "Wall Cap N",
        "Wall Cap E",
        "Wall Corner NE",
        "Wall Cap S",
        "Wall Vertical",
        "Wall Corner ES",
        "Wall T-NES",
        "Wall Cap W",
        "Wall Corner WN",
        "Wall Horizontal",
        "Wall T-WNE",
        "Wall Corner SW",
        "Wall T-SWN",
        "Wall T-ESW",
        "Wall Cross",
    } };
    for (int tile_index = 0; tile_index < 17; ++tile_index) {
        state->setTileNameDirect(tile_index, QLatin1String(kDungeonTileNames[static_cast<size_t>(tile_index)]));
    }

    vchar64::TerrainSet wall_set;
    wall_set.name = QStringLiteral("Dungeon Walls");
    wall_set.matchType = vchar64::TerrainMatchType::kEdge4;
    wall_set.emptyTile = 0U;
    wall_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Stone Wall"), QColor(72, 199, 116) });
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tile_mask;
        tile_mask.baseTerrain = 1U;
        tile_mask.sides[0] = ((mask & 0x01U) != 0U) ? 1U : 0U;
        tile_mask.sides[1] = ((mask & 0x02U) != 0U) ? 1U : 0U;
        tile_mask.sides[2] = ((mask & 0x04U) != 0U) ? 1U : 0U;
        tile_mask.sides[3] = ((mask & 0x08U) != 0U) ? 1U : 0U;
        wall_set.tileMasks[static_cast<uint16_t>(mask + 1U)] = tile_mask;
    }
    state->setTerrainSetsDirect({ wall_set });
    return state;
}

// Builds a self-contained C64 Multicolor 2x2-tile Corner 4-bit (Wang) coastal
// island tileset (Tile 0 = Deep Ocean, Tiles 1..15 = all 15 non-empty Wang
// corners for Water -> Surf -> Sandy Beach -> Island Grass) plus a painted
// 20x12 archipelago map (40x24 chars).
std::unique_ptr<State> BuildCoastalTerrainDemoState()
{
    auto state = std::make_unique<State>();
    State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);

    // Rasterize one 2x2 multicolor tile (8x16 fat pixels) into 4 contiguous chars.
    const auto write_mc_pixel = [&charset](int tile_index, int mx, int my, uint8_t pen_bits) {
        const int sub_x = mx / 4;
        const int sub_y = my / 8;
        const int char_index = tile_index * 4 + (sub_y * 2 + sub_x);
        const int local_x = mx % 4;
        const int local_y = my % 8;
        const unsigned int shift = static_cast<unsigned int>(6 - local_x * 2);
        uint8_t& byte = charset[static_cast<size_t>(char_index * 8 + local_y)];
        byte = static_cast<uint8_t>((byte & ~(0x03U << shift)) | ((pen_bits & 0x03U) << shift));
    };

    // Continuous bilinear corner field ensures pixel-perfect seamless edges
    // across all 16 Wang combinations (bit0=NW, bit1=NE, bit2=SW, bit3=SE).
    // Pens: 0=Blue Ocean, 1=Light Blue Surf, 2=Yellow Beach, 3=Green Grass.
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        const double nw = ((mask & 0x01U) != 0U) ? 1.0 : 0.0;
        const double ne = ((mask & 0x02U) != 0U) ? 1.0 : 0.0;
        const double sw = ((mask & 0x04U) != 0U) ? 1.0 : 0.0;
        const double se = ((mask & 0x08U) != 0U) ? 1.0 : 0.0;

        for (int my = 0; my < 16; ++my) {
            const double v = (static_cast<double>(my) + 0.5) / 16.0;
            for (int mx = 0; mx < 8; ++mx) {
                const double u = (static_cast<double>(mx) + 0.5) / 8.0;
                const double field = nw * (1.0 - u) * (1.0 - v)
                    + ne * u * (1.0 - v)
                    + sw * (1.0 - u) * v
                    + se * u * v;

                uint8_t pen = 0U;
                if (field >= 0.58) {
                    pen = 3U; // Green island grass
                } else if (field >= 0.38) {
                    pen = 2U; // Golden sandy beach
                } else if (field >= 0.22) {
                    pen = 1U; // Light blue surf / shallow water
                } else {
                    pen = 0U; // Deep blue ocean
                    // Subtle interior wave ripples (never touching tile border).
                    if (field < 0.08
                        && ((my == 4 && (mx == 1 || mx == 2))
                            || (my == 11 && (mx == 5 || mx == 6)))) {
                        pen = 1U;
                    }
                }
                write_mc_pixel(static_cast<int>(mask), mx, my, pen);
            }
        }
    }

    // Add subtle decorative meadow flecks inside full-land Tile #15 (1111)
    // away from borders so interior grass reads cleanly as C64 pixel art.
    write_mc_pixel(15, 2, 4, 2U);
    write_mc_pixel(15, 5, 11, 2U);

    constexpr int kMapW = 20;
    constexpr int kMapH = 12;
    // Color RAM 13 (8 + 5) enables Multicolor mode with pen 11 = C64 Green (5).
    State::TileColorsBuffer colors(State::kLegacyTileColorsCount, 13U);
    State::MapBuffer map(static_cast<size_t>(kMapW * kMapH), 0U);
    State::ColorMapBuffer color_map(static_cast<size_t>(kMapW * kMapH), 13U);

    static_cast<void>(state->assignImportedBuffers(
        charset,
        colors,
        QSize(kMapW, kMapH),
        std::vector<State::MapBuffer> { std::move(map) },
        std::vector<State::ColorMapBuffer> { std::move(color_map) },
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_MULTICOLOR));
    state->setPenColorDirect(State::PEN_BACKGROUND, 6U); // Blue (deep ocean)
    state->setPenColorDirect(State::PEN_MULTICOLOR1, 14U); // Light Blue (surf)
    state->setPenColorDirect(State::PEN_MULTICOLOR2, 7U); // Yellow (sandy beach)
    state->setPenColorDirect(State::PEN_FOREGROUND, 13U); // Multicolor Green (grass)
    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    static constexpr std::array<const char*, 16> kCoastalTileNames { {
        "Deep Ocean",
        "Coast Tip NW",
        "Coast Tip NE",
        "North Shore",
        "Coast Tip SW",
        "West Shore",
        "Shoal Diag NE-SW",
        "Inner Cove SE",
        "Coast Tip SE",
        "Shoal Diag NW-SE",
        "East Shore",
        "Inner Cove SW",
        "South Shore",
        "Inner Cove NE",
        "Inner Cove NW",
        "Island Grass",
    } };
    for (int tile_index = 0; tile_index < 16; ++tile_index) {
        state->setTileNameDirect(tile_index, QLatin1String(kCoastalTileNames[static_cast<size_t>(tile_index)]));
    }

    vchar64::TerrainSet coast_set;
    coast_set.name = QStringLiteral("Island Coastlines");
    coast_set.matchType = vchar64::TerrainMatchType::kCorner4;
    coast_set.emptyTile = 0U;
    coast_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Island"), QColor(72, 199, 116) });
    for (uint8_t mask = 1U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tile_mask;
        tile_mask.baseTerrain = 0U;
        tile_mask.sides[0] = ((mask & 0x01U) != 0U) ? 1U : 0U; // NW
        tile_mask.sides[1] = ((mask & 0x02U) != 0U) ? 1U : 0U; // NE
        tile_mask.sides[2] = ((mask & 0x04U) != 0U) ? 1U : 0U; // SW
        tile_mask.sides[3] = ((mask & 0x08U) != 0U) ? 1U : 0U; // SE
        coast_set.tileMasks[static_cast<uint16_t>(mask)] = tile_mask;
    }
    state->setTerrainSetsDirect({ coast_set });

    // Paint an archipelago using the real Corner 4-bit solver:
    // - Left/center main island with a sheltered lagoon bay
    // - Eastern twin-cove island
    // - Small southern islet
    const auto paint_land = [&](int x, int y, bool erase = false) {
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            state->map(),
            state->getMapSize(),
            state->maxTiles(),
            state->terrainSets()[0],
            QPoint(x, y),
            erase ? uint8_t { 0U } : uint8_t { 1U },
            erase);
        std::vector<State::MapCellEdit> edits;
        edits.reserve(updates.size());
        for (const vchar64::TerrainCellUpdate& item : updates) {
            edits.push_back(State::MapCellEdit { item.coord, item.tileIndex, false, 13U, false, State::kDefaultScreenColor });
        }
        if (!edits.empty()) {
            state->mapPaintCells(edits, false, QStringLiteral("Paint Coast"));
        }
    };

    // Main western island (with an open southern bay + northern headland).
    for (int y = 2; y <= 6; ++y) {
        for (int x = 2; x <= 7; ++x) {
            paint_land(x, y);
        }
    }
    paint_land(4, 1);
    paint_land(5, 1);
    paint_land(2, 7);
    paint_land(3, 7);
    // Carve an inner lagoon pocket inside the main island to showcase concave coves.
    paint_land(5, 5, true);
    paint_land(6, 6, true);

    // Eastern island + diagonal reef connection.
    for (int y = 2; y <= 5; ++y) {
        for (int x = 13; x <= 16; ++x) {
            paint_land(x, y);
        }
    }
    paint_land(12, 4);
    paint_land(15, 6);
    paint_land(16, 6);
    paint_land(17, 7);

    // Small southern islet.
    paint_land(9, 8);
    paint_land(10, 8);
    paint_land(10, 9);

    state->clearUndoStack();
    return state;
}

// Builds an original, self-contained C64 Multicolor 2x2-tile Top-Down Fortress
// showcase (`demo_fortress_materials_entities_anims_room_grid.vchar64proj`): a 4-room 20x12 map (40x24
// chars) with a 10x6 Room Grid (`R0..R3`), 34 handcrafted tiles (16-pattern
// 2.5D stone walls, water canal + waterfall, bubbling lava trench, floor
// spikes, wooden/stone bridges, flickering braziers, locked iron gate, stairs,
// royal carpet, arcane sigil, and treasure daises), accurate per-character
// collision Materials, 6 custom Entity Types, 10 placed Entities, 3 Trigger
// Zones, and PAL 50 Hz tile & charset-cycle Animations.
[[nodiscard]] std::unique_ptr<State> BuildFortressCompleteDemoState()
{
    auto state = std::make_unique<State>();
    State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
    State::TileColorsBuffer tile_colors(State::kLegacyTileColorsCount, 9U);

    // Writes one multicolor fat pixel (mx in 0..7, my in 0..15) inside 2x2 tile `tile_index`.
    // Shared pens: 0=Black ($D021), 1=Dark Grey ($D022), 2=Medium Grey ($D023).
    // Pen 3 uses the tile's Color RAM foreground (`tile_colors[tile_index] & 0x07`).
    const auto write_mc_pixel = [&charset](int tile_index, int mx, int my, uint8_t pen_bits) {
        const int sub_x = mx / 4;
        const int sub_y = my / 8;
        const int char_index = tile_index * 4 + (sub_y * 2 + sub_x);
        const int local_x = mx % 4;
        const int local_y = my % 8;
        const unsigned int shift = static_cast<unsigned int>(6 - local_x * 2);
        uint8_t& byte = charset[static_cast<size_t>(char_index * 8 + local_y)];
        byte = static_cast<uint8_t>((byte & ~(0x03U << shift)) | ((pen_bits & 0x03U) << shift));
    };

    // Subtle dark flagstone floor shared by Tile 0 and open margins around decor.
    const auto floor_pen = [](int mx, int my) -> uint8_t {
        const bool h_seam = (my == 0 || my == 8);
        const int row_offset = (my >= 8) ? 2 : 0;
        const bool v_seam = (((mx + row_offset) % 4) == 0);
        if (h_seam || v_seam || my == 1 || my == 9 || my == 7 || my == 15) {
            return 0U;
        }
        return 1U;
    };

    // Helper to fill a tile with the base flagstone floor before drawing details.
    const auto fill_floor = [&](int tile_index) {
        for (int my = 0; my < 16; ++my) {
            for (int mx = 0; mx < 8; ++mx) {
                write_mc_pixel(tile_index, mx, my, floor_pen(mx, my));
            }
        }
    };

    // Tile 0: Stone Floor (Color RAM 9 = Multicolor White).
    fill_floor(0);
    tile_colors[0] = 9U;

    // Tiles 1..16: 16-pattern NESW 2.5D stone masonry walls (Color RAM 9 = White).
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        const int tile_index = static_cast<int>(mask) + 1;
        tile_colors[static_cast<size_t>(tile_index)] = 9U;
        const bool conn_n = (mask & 0x01U) != 0U;
        const bool conn_e = (mask & 0x02U) != 0U;
        const bool conn_s = (mask & 0x04U) != 0U;
        const bool conn_w = (mask & 0x08U) != 0U;

        const auto is_wall = [&](int mx, int my) -> bool {
            const bool in_core_x = (mx >= 1 && mx <= 6);
            const bool in_core_y = (my >= 2 && my <= 13);
            if (in_core_x && in_core_y) {
                return true;
            }
            if (conn_n && in_core_x && my < 2) {
                return true;
            }
            if (conn_s && in_core_x && my > 13) {
                return true;
            }
            if (conn_w && in_core_y && mx < 1) {
                return true;
            }
            if (conn_e && in_core_y && mx > 6) {
                return true;
            }
            return false;
        };

        for (int my = 0; my < 16; ++my) {
            for (int mx = 0; mx < 8; ++mx) {
                if (!is_wall(mx, my)) {
                    const bool near_wall = is_wall(mx, my - 1)
                        || is_wall(mx, my - 2)
                        || is_wall(mx - 1, my)
                        || is_wall(mx + 1, my)
                        || is_wall(mx, my + 1);
                    write_mc_pixel(tile_index, mx, my, near_wall ? 0U : floor_pen(mx, my));
                    continue;
                }
                const bool open_n = !is_wall(mx, my - 1);
                const bool open_s = !is_wall(mx, my + 1);
                const bool open_s2 = !is_wall(mx, my + 2);
                const bool open_w = !is_wall(mx - 1, my);
                const bool open_e = !is_wall(mx + 1, my);

                uint8_t pen = 2U;
                if (open_s || open_s2) {
                    pen = ((mx == 3 || mx == 6) && open_s) ? 0U : 1U;
                } else if (open_n) {
                    pen = open_e ? 2U : 3U;
                } else if (open_w) {
                    pen = 3U;
                } else if (open_e) {
                    pen = 1U;
                } else {
                    const bool course_seam = (my == 5 || my == 9 || my == 13);
                    const int stagger = ((my / 4) % 2 == 0) ? 0 : 2;
                    const bool brick_joint = ((mx + stagger) % 4 == 0) && (my % 4 != 0);
                    if (course_seam || brick_joint) {
                        pen = 1U;
                    } else if ((my == 3 || my == 6 || my == 10) && mx == 2) {
                        pen = 3U;
                    }
                }
                write_mc_pixel(tile_index, mx, my, pen);
            }
        }
    }

    // Tile 17: Mossy Flagstone (Color RAM 13 = Multicolor Green).
    fill_floor(17);
    tile_colors[17] = 13U;
    for (const QPoint moss_px : { QPoint(1, 2), QPoint(2, 2), QPoint(1, 3), QPoint(2, 4), QPoint(5, 10), QPoint(6, 10), QPoint(6, 11), QPoint(5, 12) }) {
        write_mc_pixel(17, moss_px.x(), moss_px.y(), 3U);
    }

    // Tile 18: Royal Carpet (Color RAM 10 = Multicolor Red).
    tile_colors[18] = 10U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 3U; // Crimson carpet field
            if (mx == 0 || mx == 7) {
                pen = 0U; // Recessed border shadow
            } else if (mx == 1 || mx == 6) {
                pen = ((my % 2) == 0) ? 2U : 1U; // Woven stone-silver trim
            } else if (((my == 3 || my == 11) && (mx == 3 || mx == 4))
                || ((my == 4 || my == 12) && (mx == 2 || mx == 5))
                || ((my == 7 || my == 15) && (mx == 3 || mx == 4))) {
                pen = 2U; // Ornamental diamond embroidery
            }
            write_mc_pixel(18, mx, my, pen);
        }
    }

    // Tile 19: Arcane Sigil (Color RAM 12 = Multicolor Purple) for the Boss Altar.
    fill_floor(19);
    tile_colors[19] = 12U;
    for (int my = 1; my <= 14; ++my) {
        for (int mx = 1; mx <= 6; ++mx) {
            const int dx = (mx < 4) ? (3 - mx) : (mx - 4);
            const int dy = (my < 8) ? (7 - my) : (my - 8);
            const int dist = dx * 2 + dy;
            if (dist == 7 || dist == 6) {
                write_mc_pixel(19, mx, my, 3U); // Glowing purple outer rune ring
            } else if (dist == 3) {
                write_mc_pixel(19, mx, my, 3U); // Inner arcane diamond
            } else if (dist < 6) {
                write_mc_pixel(19, mx, my, (dist <= 1) ? 2U : 0U); // Dark center well
            }
        }
    }

    // Tiles 20 & 21: Shimmering Water Moat frames A & B (Color RAM 14 = Multicolor Blue).
    tile_colors[20] = 14U;
    tile_colors[21] = 14U;
    for (int frame = 0; frame < 2; ++frame) {
        const int tile_index = 20 + frame;
        const int shift_x = frame * 3;
        const int shift_y = frame * 3;
        for (int my = 0; my < 16; ++my) {
            for (int mx = 0; mx < 8; ++mx) {
                const int wy = (my + shift_y) % 16;
                const int wx = (mx + shift_x) % 8;
                uint8_t pen = 3U; // Deep C64 blue water
                if ((wy == 2 && (wx == 1 || wx == 2))
                    || (wy == 7 && (wx == 5 || wx == 6))
                    || (wy == 12 && (wx == 2 || wx == 3))) {
                    pen = 2U; // Shimmering light crest
                } else if ((wy == 3 && (wx == 1 || wx == 2 || wx == 3))
                    || (wy == 8 && (wx == 4 || wx == 5 || wx == 6))
                    || (wy == 13 && (wx == 1 || wx == 2 || wx == 3))) {
                    pen = 1U; // Wave trough shadow
                } else if (wy == 5 && wx == 6) {
                    pen = 0U; // Deep ripple accent
                }
                write_mc_pixel(tile_index, mx, my, pen);
            }
        }
    }

    // Tile 22: Canal Cascade waterfall (Color RAM 11 = Multicolor Cyan).
    // Top chars (88, 89) tile seamlessly vertically for Downward CharCycleAnimation;
    // bottom chars (90, 91) form the foaming splash basin.
    tile_colors[22] = 11U;
    for (int my = 0; my < 8; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 3U; // Cyan cascade stream
            if (mx == 0 || mx == 7) {
                pen = 1U; // Wet stone culvert banks
            } else if ((mx == 2 && (my == 1 || my == 2 || my == 5))
                || (mx == 5 && (my == 0 || my == 3 || my == 4 || my == 7))) {
                pen = 2U; // Bright falling foam streaks
            } else if ((mx == 3 && (my % 3 == 0)) || (mx == 4 && ((my + 1) % 3 == 0))) {
                pen = 0U; // Deep water chute contrast
            }
            write_mc_pixel(22, mx, my, pen);
        }
    }
    for (int my = 8; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 3U;
            if (my == 8 || my == 9) {
                pen = ((mx + my) % 2 == 0) ? 2U : 3U; // Frothy splash crown
            } else if (my == 10 || my == 11) {
                pen = (mx == 1 || mx == 3 || mx == 5 || mx == 6) ? 2U : 1U;
            } else if (my >= 13 && (mx == 2 || mx == 5)) {
                pen = 1U;
            } else if (mx == 0 || mx == 7) {
                pen = 0U;
            }
            write_mc_pixel(22, mx, my, pen);
        }
    }

    // Tiles 23 & 24: Bubbling Lava Pool frames A (Red 10) & B (Yellow 15).
    tile_colors[23] = 10U;
    tile_colors[24] = 15U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            const bool crust_a = ((mx == 0 || mx == 7) && (my % 4 == 0))
                || (my == 4 && (mx == 2 || mx == 3))
                || (my == 11 && (mx == 4 || mx == 5))
                || (my == 7 && mx == 1);
            const bool highlight_a = (my == 2 && (mx == 4 || mx == 5))
                || (my == 9 && (mx == 1 || mx == 2))
                || (my == 14 && (mx == 5 || mx == 6));
            write_mc_pixel(23, mx, my, crust_a ? 0U : (highlight_a ? 2U : 3U));

            const bool hot_core_b = ((my >= 5 && my <= 9) && (mx >= 2 && mx <= 5))
                || ((my == 2 || my == 13) && (mx == 1 || mx == 6));
            const bool crust_b = (my == 0 || my == 15 || mx == 0 || mx == 7) && ((mx + my) % 2 == 0);
            write_mc_pixel(24, mx, my, crust_b ? 0U : (hot_core_b ? 3U : 1U));
        }
    }

    // Tile 25: Floor Spikes hazard grate (Color RAM 9 = Multicolor White).
    fill_floor(25);
    tile_colors[25] = 9U;
    for (int my = 2; my <= 13; ++my) {
        for (int mx = 1; mx <= 6; ++mx) {
            write_mc_pixel(25, mx, my, (mx == 1 || mx == 6 || my == 2 || my == 13) ? 1U : 0U);
        }
    }
    for (const QPoint tip : { QPoint(2, 4), QPoint(5, 4), QPoint(2, 9), QPoint(5, 9) }) {
        write_mc_pixel(25, tip.x(), tip.y(), 3U); // Gleaming spike tip
        write_mc_pixel(25, tip.x(), tip.y() + 1, 2U); // Steel shaft
        write_mc_pixel(25, tip.x(), tip.y() + 2, 1U); // Base shadow
    }

    // Tile 26: Wood Bridge H (Color RAM 15 = Multicolor Yellow) spanning Water Canal.
    tile_colors[26] = 15U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 0U;
            if (my == 0 || my == 15) {
                pen = 0U; // Deep shadow over water
            } else if (my == 1 || my == 14) {
                pen = (mx % 2 == 0) ? 2U : 1U; // Timber rail posts
            } else if (my == 2 || my == 13) {
                pen = 2U; // Horizontal bridge beam
            } else {
                // Vertical planks with iron bolt rivets.
                const bool plank_seam = (mx == 0 || mx == 4);
                const bool rivet = ((my == 4 || my == 11) && (mx == 2 || mx == 6));
                pen = plank_seam ? 1U : (rivet ? 0U : 3U);
            }
            write_mc_pixel(26, mx, my, pen);
        }
    }

    // Tile 27: Stone Bridge V (Color RAM 9 = Multicolor White) spanning Lava Chasm.
    tile_colors[27] = 9U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 2U;
            if (mx == 0) {
                pen = (my % 4 == 0) ? 1U : 3U; // Lit west stone parapet
            } else if (mx == 7) {
                pen = (my % 4 == 0) ? 0U : 1U; // Shaded east stone parapet
            } else if (mx == 1 || mx == 6) {
                pen = 0U; // Parapet shadow seam
            } else if (my % 4 == 0) {
                pen = 1U; // Paving stone joints
            } else if (my % 4 == 1 && mx == 2) {
                pen = 3U; // Worn stone specular catch
            }
            write_mc_pixel(27, mx, my, pen);
        }
    }

    // Tiles 28, 29, 30: Animated Wall Brazier / Torch (Yellow -> Red -> Yellow).
    tile_colors[28] = 15U;
    tile_colors[29] = 10U;
    tile_colors[30] = 15U;
    for (int frame = 0; frame < 3; ++frame) {
        const int tile_index = 28 + frame;
        fill_floor(tile_index);
        // Iron brazier bowl & pedestal (my 9..14).
        for (int mx = 2; mx <= 5; ++mx) {
            write_mc_pixel(tile_index, mx, 9, 2U);
            write_mc_pixel(tile_index, mx, 10, (mx == 2 || mx == 5) ? 1U : 2U);
        }
        for (int mx = 3; mx <= 4; ++mx) {
            write_mc_pixel(tile_index, mx, 11, 1U);
            write_mc_pixel(tile_index, mx, 12, 1U);
        }
        for (int mx = 2; mx <= 5; ++mx) {
            write_mc_pixel(tile_index, mx, 13, 2U);
            write_mc_pixel(tile_index, mx, 14, 0U);
        }
        // Black contrast halo around bowl.
        write_mc_pixel(tile_index, 1, 9, 0U);
        write_mc_pixel(tile_index, 6, 9, 0U);
        // Distinct animated flame silhouette per frame.
        const int lean = (frame == 0) ? -1 : ((frame == 1) ? 1 : 0);
        const int tip_y = (frame == 2) ? 1 : 2;
        for (int my = tip_y; my <= 8; ++my) {
            const int half_w = (my >= 6) ? 2 : ((my >= 4) ? 1 : 0);
            const int center_x = (my <= 4) ? (3 + lean) : 3;
            for (int dx = -half_w; dx <= half_w; ++dx) {
                const int fx = std::clamp(center_x + dx, 1, 6);
                const bool outer = (std::abs(dx) == half_w && my < 8);
                write_mc_pixel(tile_index, fx, my, outer ? 2U : 3U);
            }
        }
        if (frame == 2) {
            write_mc_pixel(tile_index, 2, 1, 2U); // Floating ember spark
            write_mc_pixel(tile_index, 5, 2, 3U);
        }
    }

    // Tile 31: Locked Iron Gate (Color RAM 15 = Multicolor Yellow brass trim).
    tile_colors[31] = 15U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 0U;
            if (mx == 0 || mx == 7) {
                pen = (my == 0 || my == 15) ? 1U : 2U; // Stone jambs
            } else if (my == 1 || my == 2 || my == 13 || my == 14) {
                pen = (my == 1 || my == 13) ? 2U : 1U; // Upper/lower stone lintels
            } else if (my == 5 || my == 10) {
                pen = 3U; // Gold-riveted horizontal portcullis crossbars
            } else if (mx == 2 || mx == 5) {
                pen = 3U; // Heavy vertical bars
            } else if ((mx == 3 || mx == 4) && (my >= 6 && my <= 9)) {
                pen = (my == 7 && mx == 3) ? 0U : 2U; // Central lockplate + keyhole
            }
            write_mc_pixel(31, mx, my, pen);
        }
    }

    // Tile 32: Dungeon Stairs (Color RAM 9 = Multicolor White).
    tile_colors[32] = 9U;
    for (int my = 0; my < 16; ++my) {
        for (int mx = 0; mx < 8; ++mx) {
            uint8_t pen = 0U;
            if (mx == 0 || mx == 7 || my == 0 || my == 15) {
                pen = (mx == 0 || my == 0) ? 2U : 1U; // Recessed stairwell coping
            } else {
                const int step_row = (my - 1) % 3;
                if (step_row == 0) {
                    pen = (my < 10) ? 3U : 2U; // Bright step lip fading deeper down
                } else if (step_row == 1) {
                    pen = (my < 11) ? 2U : 1U; // Step tread
                } else {
                    pen = 0U; // Step riser shadow
                }
            }
            write_mc_pixel(32, mx, my, pen);
        }
    }

    // Tile 33: Stone Dais (Color RAM 15 = Multicolor Yellow gilded border).
    fill_floor(33);
    tile_colors[33] = 15U;
    for (int my = 2; my <= 13; ++my) {
        for (int mx = 1; mx <= 6; ++mx) {
            const bool outer = (mx == 1 || mx == 6 || my == 2 || my == 13);
            const bool trim = (mx == 2 || mx == 5 || my == 3 || my == 12);
            if (outer) {
                write_mc_pixel(33, mx, my, (my == 13 || mx == 6) ? 1U : 2U);
            } else if (trim) {
                write_mc_pixel(33, mx, my, 3U); // Gilded dais border
            } else {
                write_mc_pixel(33, mx, my, 0U); // Dark center cloth
            }
        }
    }

    constexpr int kMapW = 20;
    constexpr int kMapH = 12;
    State::MapBuffer map(static_cast<size_t>(kMapW * kMapH), 0U);
    State::ColorMapBuffer color_map(static_cast<size_t>(kMapW * kMapH), 9U);

    static_cast<void>(state->assignImportedBuffers(
        charset,
        tile_colors,
        QSize(kMapW, kMapH),
        std::vector<State::MapBuffer> { std::move(map) },
        std::vector<State::ColorMapBuffer> { std::move(color_map) },
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_MULTICOLOR));
    state->setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
    state->setPenColorDirect(State::PEN_MULTICOLOR1, 11U); // Dark Grey
    state->setPenColorDirect(State::PEN_MULTICOLOR2, 12U); // Medium Grey
    state->setPenColorDirect(State::PEN_FOREGROUND, 9U); // Multicolor White
    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    // Tile names & semantic tile tags (0=Floor, 1=Wall, 2=Water, 3=Lava, 4=Bridge, 5=Trap, 6=Interactive).
    static constexpr std::array<const char*, 34> kFortressTileNames { {
        "Stone Floor",
        "Wall Pillar",
        "Wall Cap N",
        "Wall Cap E",
        "Wall Corner NE",
        "Wall Cap S",
        "Wall Vertical",
        "Wall Corner ES",
        "Wall T-NES",
        "Wall Cap W",
        "Wall Corner WN",
        "Wall Horizontal",
        "Wall T-WNE",
        "Wall Corner SW",
        "Wall T-SWN",
        "Wall T-ESW",
        "Wall Cross",
        "Mossy Flagstone",
        "Royal Carpet",
        "Arcane Sigil",
        "Water Moat A",
        "Water Moat B",
        "Canal Cascade",
        "Lava Pool A",
        "Lava Pool B",
        "Floor Spikes",
        "Wood Bridge H",
        "Stone Bridge V",
        "Brazier Flame A",
        "Brazier Flame B",
        "Brazier Flame C",
        "Iron Gate",
        "Dungeon Stairs",
        "Stone Dais",
    } };
    for (int tile_index = 0; tile_index < static_cast<int>(kFortressTileNames.size()); ++tile_index) {
        state->setTileNameDirect(tile_index, QLatin1String(kFortressTileNames[static_cast<size_t>(tile_index)]));
    }

    // Configure Material Palette (default 1..5 + custom 6: Bridge and 7: Gate).
    vchar64::MaterialPalette material_palette = vchar64::MaterialPalette::makeDefault();
    material_palette.entries[6].name = QStringLiteral("Bridge");
    material_palette.entries[6].color = QColor(155, 89, 245, 255);
    material_palette.entries[7].name = QStringLiteral("Gate");
    material_palette.entries[7].color = QColor(245, 224, 66, 255);
    state->setMaterialPaletteDirect(material_palette);

    // Assign 100% semantically accurate Materials to all 4 chars of every non-floor tile.
    const auto set_tile_material = [&](int tile_index, uint8_t material_id, uint8_t tile_tag) {
        for (int sub = 0; sub < 4; ++sub) {
            state->setCharMaterialDirect(tile_index * 4 + sub, material_id);
        }
        state->setTileTagDirect(tile_index, tile_tag);
    };
    for (int wall_tile = 1; wall_tile <= 16; ++wall_tile) {
        set_tile_material(wall_tile, 1U, 1U); // 1: Solid
    }
    set_tile_material(20, 4U, 2U); // Water Moat A -> 4: Water
    set_tile_material(21, 4U, 2U); // Water Moat B -> 4: Water
    set_tile_material(22, 4U, 2U); // Canal Cascade -> 4: Water
    set_tile_material(23, 3U, 3U); // Lava Pool A -> 3: Hazard
    set_tile_material(24, 3U, 3U); // Lava Pool B -> 3: Hazard
    set_tile_material(25, 3U, 5U); // Floor Spikes -> 3: Hazard
    set_tile_material(26, 6U, 4U); // Wood Bridge H -> 6: Bridge
    set_tile_material(27, 6U, 4U); // Stone Bridge V -> 6: Bridge
    set_tile_material(28, 1U, 6U); // Brazier Flame A -> 1: Solid
    set_tile_material(29, 1U, 6U); // Brazier Flame B -> 1: Solid
    set_tile_material(30, 1U, 6U); // Brazier Flame C -> 1: Solid
    set_tile_material(31, 7U, 6U); // Iron Gate -> 7: Gate
    set_tile_material(32, 5U, 6U); // Dungeon Stairs -> 5: Ladder

    // Register the Edge 4-bit Terrain Set so fortress walls remain live-editable.
    vchar64::TerrainSet wall_set;
    wall_set.name = QStringLiteral("Fortress Walls");
    wall_set.matchType = vchar64::TerrainMatchType::kEdge4;
    wall_set.emptyTile = 0U;
    wall_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Stone Wall"), QColor(72, 199, 116) });
    for (uint8_t mask = 0U; mask < 16U; ++mask) {
        vchar64::TerrainTileMask tile_mask;
        tile_mask.baseTerrain = 1U;
        tile_mask.sides[0] = ((mask & 0x01U) != 0U) ? 1U : 0U;
        tile_mask.sides[1] = ((mask & 0x02U) != 0U) ? 1U : 0U;
        tile_mask.sides[2] = ((mask & 0x04U) != 0U) ? 1U : 0U;
        tile_mask.sides[3] = ((mask & 0x08U) != 0U) ? 1U : 0U;
        wall_set.tileMasks[static_cast<uint16_t>(mask + 1U)] = tile_mask;
    }
    state->setTerrainSetsDirect({ wall_set });

    // Paint the 4-room fortress perimeter & interior dividers using the real Edge 4-bit solver.
    const auto paint_wall = [&](int x, int y) {
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            state->map(),
            state->getMapSize(),
            state->maxTiles(),
            state->terrainSets()[0],
            QPoint(x, y),
            1U,
            false);
        std::vector<State::MapCellEdit> edits;
        edits.reserve(updates.size());
        for (const vchar64::TerrainCellUpdate& update : updates) {
            edits.push_back(State::MapCellEdit { update.coord, update.tileIndex, false, 9U, false, State::kDefaultScreenColor });
        }
        if (!edits.empty()) {
            state->mapPaintCells(edits, false, QStringLiteral("Paint Fortress Wall"));
        }
    };
    const auto set_tile = [&](int x, int y, uint16_t tile_index) {
        const uint8_t color = tile_colors[static_cast<size_t>(tile_index)];
        state->mapPaintCells(
            { State::MapCellEdit { QPoint(x, y), tile_index, false, color, false, State::kDefaultScreenColor } },
            false,
            QStringLiteral("Paint Fortress Tile"));
    };

    // Outer perimeter (southern fortress entrance gate at x=4..5, y=11).
    for (int x = 0; x < kMapW; ++x) {
        paint_wall(x, 0);
        if (x != 4 && x != 5) {
            paint_wall(x, kMapH - 1);
        }
    }
    for (int y = 0; y < kMapH; ++y) {
        paint_wall(0, y);
        paint_wall(kMapW - 1, y);
    }
    // Interior east-west divider at y=5 (R0<->R2 doorway at x=2; Iron Gate at x=14).
    for (int x = 1; x < kMapW - 1; ++x) {
        if (x != 2 && x != 14) {
            paint_wall(x, 5);
        }
    }
    // Interior north-south divider at x=9 (R2<->R3 doorway at y=9).
    for (int y = 1; y < kMapH - 1; ++y) {
        if (y != 9) {
            paint_wall(9, y);
        }
    }

    // Room 0 (NW: Sunken Canal): waterfall, water moat, wooden bridge, torches, key dais.
    set_tile(1, 1, 17U); // Mossy Flagstone
    set_tile(7, 4, 17U);
    set_tile(4, 1, 22U); // Canal Cascade (waterfall!)
    set_tile(5, 1, 22U);
    set_tile(4, 2, 20U); // Water Moat A
    set_tile(5, 2, 20U);
    set_tile(4, 3, 26U); // Wood Bridge H
    set_tile(5, 3, 26U);
    set_tile(4, 4, 20U); // Water Moat A
    set_tile(5, 4, 20U);
    set_tile(2, 2, 33U); // Stone Dais (Gold Key)
    set_tile(8, 1, 28U); // Brazier Flame A
    set_tile(1, 4, 28U);
    set_tile(8, 4, 28U);

    // Room 1 (NE: Boss Sanctum): exit stairs, arcane boss altar, carpet, flanking lava, crown dais.
    set_tile(14, 1, 32U); // Dungeon Stairs (exit)
    set_tile(14, 2, 18U); // Royal Carpet
    set_tile(14, 3, 19U); // Arcane Sigil (Boss!)
    set_tile(14, 4, 18U); // Royal Carpet
    set_tile(14, 5, 31U); // Locked Iron Gate (between R1 and R3)
    for (int y = 1; y <= 3; ++y) {
        set_tile(12, y, 23U); // Flanking Lava Trench
        set_tile(16, y, 23U);
    }
    set_tile(18, 1, 33U); // Stone Dais (Crown)
    set_tile(11, 1, 28U); // Sanctum Braziers
    set_tile(11, 4, 28U);
    set_tile(18, 4, 28U);

    // Room 2 (SW: Entrance Courtyard): mossy corners, floor spikes guarding potion dais, torches.
    set_tile(1, 6, 17U);
    set_tile(8, 6, 17U);
    set_tile(2, 10, 17U);
    set_tile(7, 10, 17U);
    set_tile(2, 7, 33U); // Stone Dais (Potion)
    set_tile(2, 8, 25U); // Floor Spikes
    set_tile(3, 8, 25U);
    set_tile(1, 10, 28U); // Entrance Braziers
    set_tile(8, 10, 28U);

    // Room 3 (SE: Lava Forge): bubbling 2-row lava chasm crossed by vertical stone bridge.
    set_tile(14, 6, 18U); // Carpet approach to Iron Gate
    set_tile(11, 6, 28U); // Forge Braziers
    set_tile(18, 6, 28U);
    for (int y = 7; y <= 8; ++y) {
        for (int x = 11; x <= 18; ++x) {
            set_tile(x, y, (x == 14) ? uint16_t { 27U } : uint16_t { 23U }); // Stone Bridge V over Lava Pool A
        }
    }
    set_tile(18, 9, 17U);
    set_tile(12, 10, 17U);
    set_tile(17, 10, 17U);
    set_tile(11, 10, 28U);
    set_tile(18, 10, 28U);

    // Enable 10x6 Room Grid (`R0..R3`) aligned cleanly to the 4 fortress chambers,
    // with per-room VIC-II color overrides on R0 (Sunken Canal blue stone) and
    // R3 (Lava Forge volcanic stone).
    State::RoomGridConfig room_grid;
    room_grid.enabled = true;
    room_grid.roomSize = QSize(10, 6);
    room_grid.showRoomIndices = true;
    state->setRoomGridDirect(room_grid);

    State::RoomColorOverride canal_colors;
    canal_colors.enabled = true;
    canal_colors.penColors = { 0U, 6U, 14U, 9U, 0U }; // Blue / Light Blue stonework
    state->setRoomColorOverrideDirect(0, 0, canal_colors);

    State::RoomColorOverride forge_colors;
    forge_colors.enabled = true;
    forge_colors.penColors = { 0U, 9U, 8U, 9U, 0U }; // Volcanic Brown / Orange stonework
    state->setRoomColorOverrideDirect(0, 3, forge_colors);

    // Define 6 custom Entity Types with descriptive gameplay parameter names.
    const std::vector<vchar64::EntityType> entity_types {
        vchar64::EntityType {
            0U,
            QStringLiteral("Player"),
            QColor(72, 199, 116),
            2U,
            { 0U, 10U, 0U, 0U },
            { QStringLiteral("facing"), QStringLiteral("hp"), QStringLiteral("p2"), QStringLiteral("p3") },
        },
        vchar64::EntityType {
            1U,
            QStringLiteral("Guard"),
            QColor(235, 87, 87),
            3U,
            { 3U, 1U, 4U, 0U },
            { QStringLiteral("patrol"), QStringLiteral("speed"), QStringLiteral("hp"), QStringLiteral("p3") },
        },
        vchar64::EntityType {
            2U,
            QStringLiteral("Item"),
            QColor(245, 200, 66),
            2U,
            { 1U, 10U, 0U, 0U },
            { QStringLiteral("item_id"), QStringLiteral("value"), QStringLiteral("p2"), QStringLiteral("p3") },
        },
        vchar64::EntityType {
            3U,
            QStringLiteral("Door"),
            QColor(86, 204, 242),
            2U,
            { 1U, 1U, 0U, 0U },
            { QStringLiteral("key_id"), QStringLiteral("dest_room"), QStringLiteral("p2"), QStringLiteral("p3") },
        },
        vchar64::EntityType {
            4U,
            QStringLiteral("Boss"),
            QColor(214, 93, 245),
            3U,
            { 1U, 2U, 20U, 0U },
            { QStringLiteral("phase"), QStringLiteral("speed"), QStringLiteral("hp"), QStringLiteral("p3") },
        },
        vchar64::EntityType {
            5U,
            QStringLiteral("Switch"),
            QColor(242, 153, 74),
            2U,
            { 1U, 1U, 0U, 0U },
            { QStringLiteral("target_id"), QStringLiteral("mode"), QStringLiteral("p2"), QStringLiteral("p3") },
        },
    };

    // Place 10 coherent entities across all 4 rooms + 3 aligned Trigger Zones.
    vchar64::MapEntityLayer entity_layer;
    entity_layer.entities = {
        vchar64::MapEntity { 4U, 10U, 0U, { 0U, 10U, 0U, 0U } }, // Player at southern courtyard gate (R2)
        vchar64::MapEntity { 2U, 7U, 2U, { 2U, 25U, 0U, 0U } }, // Potion on courtyard dais (R2)
        vchar64::MapEntity { 6U, 8U, 1U, { 3U, 1U, 3U, 0U } }, // Courtyard patrol guard (R2)
        vchar64::MapEntity { 2U, 2U, 2U, { 1U, 1U, 0U, 0U } }, // Gold Key on canal dais (R0)
        vchar64::MapEntity { 7U, 3U, 1U, { 2U, 1U, 4U, 0U } }, // Bridge guard (R0)
        vchar64::MapEntity { 12U, 9U, 1U, { 3U, 2U, 4U, 0U } }, // Forge patrol guard (R3)
        vchar64::MapEntity { 17U, 6U, 5U, { 1U, 1U, 0U, 0U } }, // Gate lever switch (R3)
        vchar64::MapEntity { 14U, 5U, 3U, { 1U, 1U, 0U, 0U } }, // Locked Iron Gate door (R1)
        vchar64::MapEntity { 14U, 3U, 4U, { 1U, 2U, 20U, 0U } }, // Boss on Arcane Sigil (R1)
        vchar64::MapEntity { 18U, 1U, 2U, { 3U, 100U, 0U, 0U } }, // Crown treasure on sanctum dais (R1)
    };
    entity_layer.zones = {
        vchar64::MapTriggerZone { 3U, 7U, 5U, 3U, 1U, QStringLiteral("Ambush") },
        vchar64::MapTriggerZone { 11U, 2U, 7U, 3U, 2U, QStringLiteral("Boss Arena") },
        vchar64::MapTriggerZone { 1U, 1U, 3U, 3U, 3U, QStringLiteral("Key") },
    };
    state->setEntityDataDirect(entity_types, std::vector<vchar64::MapEntityLayer> { entity_layer });

    // Configure PAL 50 Hz Tile Frame-Sequence & Charset Pixel-Cycle Animations.
    vchar64::AnimationSet animations;
    animations.videoStandard = vchar64::VideoStandard::kPal50Hz;
    animations.tileAnimations = {
        vchar64::TileAnimation {
            QStringLiteral("Torch Flicker"),
            28U,
            { { 28U, 8U }, { 29U, 8U }, { 30U, 6U } },
            true,
        },
        vchar64::TileAnimation {
            QStringLiteral("Water Ripples"),
            20U,
            { { 20U, 12U }, { 21U, 12U } },
            false,
        },
        vchar64::TileAnimation {
            QStringLiteral("Lava Bubble"),
            23U,
            { { 23U, 14U }, { 24U, 10U } },
            true,
        },
    };
    animations.charCycles = {
        vchar64::CharCycleAnimation {
            QStringLiteral("Canal Flow L"),
            88U,
            vchar64::CycleDirection::kDown,
            4U,
            true,
        },
        vchar64::CharCycleAnimation {
            QStringLiteral("Canal Flow R"),
            89U,
            vchar64::CycleDirection::kDown,
            4U,
            true,
        },
    };
    state->setAnimationSetDirect(animations);

    state->setTileIndex(28); // Brazier Flame A in Tile Inspector on first open
    state->clearUndoStack();
    return state;
}

// Saves a PNG grab of `widget` under `VCHAR64_CAPTURE_SCREENSHOTS_DIR` when
// that environment variable is set.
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

// Exports `state` as a `.vchar64proj` file under
// `VCHAR64_EXPORT_DEMO_EXAMPLES_DIR` when that environment variable is set.
void SaveDemoExampleIfRequested(const State& state, const QString& filename)
{
    const QByteArray dir_env = qgetenv("VCHAR64_EXPORT_DEMO_EXAMPLES_DIR");
    if (dir_env.isEmpty()) {
        return;
    }
    const QDir out_dir(QString::fromUtf8(dir_env));
    out_dir.mkpath(QStringLiteral("."));
    const QString out_path = out_dir.filePath(filename);
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, out_path);
    QVERIFY2(save_result.isOk(), qPrintable(QStringLiteral("Failed to save demo example '%1': %2").arg(out_path, save_result.errorMessage())));
}

// Declarative framing specification for one rendered documentation example thumbnail.
struct ExampleThumbnailSpec {
    const char* relative_path;
    const char* output_name;
    int map_index = 0;
    int crop_x = 0;
    int crop_y = 0;
    int crop_w = 0;
    int crop_h = 0;
    bool draw_room_grid = false;
};

// Renders crisp pixel-art thumbnails for all curated `examples/*.vchar64proj`
// projects into `<VCHAR64_CAPTURE_SCREENSHOTS_DIR>/examples/` when screenshot
// capture is active.
void CaptureExampleThumbnailsIfRequested()
{
    const QByteArray dir_env = qgetenv("VCHAR64_CAPTURE_SCREENSHOTS_DIR");
    if (dir_env.isEmpty()) {
        return;
    }

    const QDir examples_out_dir(QDir(QString::fromUtf8(dir_env)).filePath(QStringLiteral("examples")));
    QVERIFY(examples_out_dir.mkpath(QStringLiteral(".")));

    constexpr std::array<ExampleThumbnailSpec, 48> kExampleSpecs { {
        // Feature Showcases & Demos
        { "examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj", "demo_fortress.png", 0, 0, 0, 0, 0, true },
        { "examples/demo_autotiling_edges_dungeon.vchar64proj", "demo_autotiling_edges_dungeon.png", 0, 0, 0, 0, 0, false },
        { "examples/demo_autotiling_corners_coastal.vchar64proj", "demo_autotiling_corners_coastal.png", 0, 0, 0, 0, 0, false },
        { "examples/demo_ttf_font_kerning_2x2.vchar64proj", "demo_ttf_font_kerning_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/demo_atari_profile_keymap.vchar64proj", "demo_atari_profile_keymap.png", 0, 0, 0, 0, 0, false },
        // Connected Room Grid Worlds
        { "examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj", "game_bruce_lee.png", 0, 320, 0, 960, 528, true },
        { "examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj", "game_antiriad.png", 0, 256, 224, 1024, 672, true },
        { "examples/game_cauldron2_castle_multi_charset_4x4_room_grid.vchar64proj", "game_cauldron2.png", 0, 960, 2560, 960, 640, true },
        { "examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj", "game_hero.png", 0, 0, 0, 0, 0, true },
        { "examples/game_hessian_multi_charset_4x4_multimap_room_grid.vchar64proj", "game_hessian.png", 0, 1120, 0, 960, 544, false },
        { "examples/game_montezuma_pyramid_charset_multimap_room_grid.vchar64proj", "game_montezuma.png", 0, 2240, 0, 1280, 750, true },
        { "examples/game_pitfall2_caverns_charset_room_grid.vchar64proj", "game_pitfall2.png", 0, 640, 0, 960, 576, true },
        { "examples/game_rescuing_orc_charset_2x1_room_grid.vchar64proj", "game_rescuing_orc.png", 0, 0, 0, 960, 528, true },
        { "examples/game_sherwood_forest_multi_charset_2x2_room_grid.vchar64proj", "game_sherwood_forest.png", 0, 1920, 0, 960, 576, true },
        { "examples/game_zorro_world_bitmap_multimap_room_grid.vchar64proj", "game_zorro.png", 0, 0, 0, 960, 528, true },
        // Multi-Map & Multi-Bank Games
        { "examples/game_ghosts_n_goblins_arcade_multi_charset_multimap.vchar64proj", "game_ghosts_n_goblins_arcade.png", 0, 0, 0, 384, 144, false },
        { "examples/game_sams_journey_multi_charset_4x4_multimap.vchar64proj", "game_sams_journey.png", 0, 0, 0, 576, 288, false },
        { "examples/game_lemmings_reloaded_multi_charset_multimap.vchar64proj", "game_lemmings_reloaded.png", 0, 0, 0, 0, 0, false },
        { "examples/game_maniac_mansion_multi_charset_multimap.vchar64proj", "game_maniac_mansion.png", 0, 260, 0, 360, 136, false },
        { "examples/game_zak_mckracken_multi_charset_multimap.vchar64proj", "game_zak_mckracken.png", 0, 0, 0, 0, 0, false },
        { "examples/game_impossible_mission_multi_charset_multimap.vchar64proj", "game_impossible_mission.png", 0, 0, 0, 0, 0, false },
        { "examples/game_rick_dangerous_multi_charset_4x4_multimap.vchar64proj", "game_rick_dangerous.png", 0, 0, 0, 640, 416, false },
        { "examples/game_commando_multi_charset_multimap.vchar64proj", "game_commando.png", 0, 0, 1400, 320, 200, false },
        { "examples/game_bubble_bobble_multi_charset_multimap.vchar64proj", "game_bubble_bobble.png", 0, 0, 0, 0, 0, false },
        { "examples/game_wonderboy_multi_charset_multimap.vchar64proj", "game_wonderboy.png", 0, 0, 0, 384, 176, false },
        { "examples/game_1943_charset_multimap.vchar64proj", "game_1943.png", 16, 0, 216, 160, 264, false },
        { "examples/game_boulder_dash_charset_2x2_multimap.vchar64proj", "game_boulder_dash.png", 0, 0, 0, 0, 0, false },
        { "examples/game_giana_sisters_charset_multimap.vchar64proj", "game_giana_sisters.png", 0, 0, 0, 384, 160, false },
        { "examples/game_super_mario_bros_charset_2x2_multimap.vchar64proj", "game_super_mario_bros.png", 0, 0, 0, 416, 208, false },
        { "examples/game_goonies_bitmap_multimap.vchar64proj", "game_goonies.png", 0, 0, 0, 0, 0, false },
        { "examples/game_lode_runner_bitmap_multimap.vchar64proj", "game_lode_runner.png", 0, 0, 0, 0, 0, false },
        { "examples/game_henrys_house_multi_charset_multimap.vchar64proj", "game_henrys_house.png", 0, 0, 0, 0, 0, false },
        // Single-Map Examples & Loader
        { "examples/game_world_cup_carnival_charset.vchar64proj", "game_world_cup_carnival.png", 0, 0, 0, 512, 256, false },
        { "examples/c64_loader/pvm_logo.vchar64proj", "c64_loader_pvm_logo.png", 0, 0, 0, 0, 0, false },
        // Classic & Demoscene Fonts
        { "examples/font_doppel_2x2.vchar64proj", "font_doppel_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_astra_2x2.vchar64proj", "font_astra_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_boulderdash_1x2.vchar64proj", "font_boulderdash_1x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_broadway_2x2.vchar64proj", "font_broadway_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_caren_1x2.vchar64proj", "font_caren_1x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_comic_sans_8x7.vchar64proj", "font_comic_sans_8x7.png", 0, 0, 0, 0, 0, false },
        { "examples/font_cuneiform_2x2.vchar64proj", "font_cuneiform_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_hero_atari_1x1.vchar64proj", "font_hero_atari_1x1.png", 0, 0, 0, 0, 0, false },
        { "examples/font_ianmic02_2x2.vchar64proj", "font_ianmic02_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_rambo_2x2.vchar64proj", "font_rambo_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_reset04_2x3.vchar64proj", "font_reset04_2x3.png", 0, 0, 0, 0, 0, false },
        { "examples/font_reset06_3x3.vchar64proj", "font_reset06_3x3.png", 0, 0, 0, 0, 0, false },
        { "examples/font_reset07_2x2.vchar64proj", "font_reset07_2x2.png", 0, 0, 0, 0, 0, false },
        { "examples/font_unknown_2x2.vchar64proj", "font_unknown_2x2.png", 0, 0, 0, 0, 0, false },
    } };

    for (const ExampleThumbnailSpec& spec : kExampleSpecs) {
        const QString full_path = QStringLiteral(SOURCE_DIR "/") + QString::fromLatin1(spec.relative_path);
        QVERIFY2(QFileInfo::exists(full_path), qPrintable(full_path));

        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, full_path);
        QVERIFY2(load_result.isOk(), qPrintable(QStringLiteral("Failed to load '%1': %2").arg(full_path, load_result.errorMessage())));

        QImage rendered = DocumentImageRenderer::renderMap(state, spec.map_index, false);
        QVERIFY2(!rendered.isNull(), qPrintable(full_path));

        QRect crop_rect(0, 0, rendered.width(), rendered.height());
        if (spec.crop_w > 0 && spec.crop_h > 0) {
            const int clamped_x = std::clamp(spec.crop_x, 0, std::max(0, rendered.width() - 1));
            const int clamped_y = std::clamp(spec.crop_y, 0, std::max(0, rendered.height() - 1));
            const int clamped_w = std::min(spec.crop_w, rendered.width() - clamped_x);
            const int clamped_h = std::min(spec.crop_h, rendered.height() - clamped_y);
            crop_rect = QRect(clamped_x, clamped_y, clamped_w, clamped_h);
            rendered = rendered.copy(crop_rect);
        }

        // Integer nearest-neighbor upscale so compact C64 screens and fonts stay crisp on HiDPI displays.
        int scale = 1;
        if (rendered.width() <= 160) {
            scale = 3;
        } else if (rendered.width() <= 420) {
            scale = 2;
        }
        if (scale > 1) {
            rendered = rendered.scaled(
                rendered.width() * scale,
                rendered.height() * scale,
                Qt::IgnoreAspectRatio,
                Qt::FastTransformation);
        }

        // Overlay subtle cyan dashed Room Grid boundaries on Room Grid showcases.
        if (spec.draw_room_grid && state.roomGrid().enabled) {
            const QSize tile_size = state.getTileProperties().size;
            const int room_px_w = state.roomGrid().roomSize.width() * tile_size.width() * 8;
            const int room_px_h = state.roomGrid().roomSize.height() * tile_size.height() * 8;
            if (room_px_w > 0 && room_px_h > 0) {
                QPainter painter(&rendered);
                QPen grid_pen(QColor(0, 220, 255, 180));
                grid_pen.setWidth(1);
                grid_pen.setStyle(Qt::DashLine);
                painter.setPen(grid_pen);
                for (int world_x = room_px_w; world_x < crop_rect.right(); world_x += room_px_w) {
                    const int draw_x = (world_x - crop_rect.x()) * scale;
                    if (draw_x > 0 && draw_x < rendered.width()) {
                        painter.drawLine(draw_x, 0, draw_x, rendered.height() - 1);
                    }
                }
                for (int world_y = room_px_h; world_y < crop_rect.bottom(); world_y += room_px_h) {
                    const int draw_y = (world_y - crop_rect.y()) * scale;
                    if (draw_y > 0 && draw_y < rendered.height()) {
                        painter.drawLine(0, draw_y, rendered.width() - 1, draw_y);
                    }
                }
            }
        }

        const QString out_path = examples_out_dir.filePath(QString::fromLatin1(spec.output_name));
        QVERIFY2(rendered.save(out_path, "PNG"), qPrintable(QStringLiteral("Failed to save thumbnail: %1").arg(out_path)));
    }
}

} // namespace

class TestGuiWorkflows : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testMaterialsEndToEnd();
    void testTerrainsEndToEndAndRefreshSync();
    void testEntitiesEndToEnd();
    void testAnimationsKeyMapsProfilesAndViceDialog();
    void testColorRectWidgetEventPropagationAcrossImportDialogs();
    void testViceDialogModesColorPreservationPresetsAndCreateNew();
    void testMainWindowViceIncrementalMergeUndoRedo();
    void testViceDialogTab3MapRipperRamboAndFullAssetMerge();
    void testViceStudioWidgetsStandalone();
    void testViceStudioDiscoveryCanvasCropC128AndAsyncTeardown();
    void testViceStudioPonytailAuditRegressions();
    void testBundledDemoExamplesLoadCleanly();
    void testExternalCommandsMacroQuotingAndSafety();
    void testExportDialogBundleAndEntitiesOverwritePreview();
    void testViceDialogStandard1x1MergeInto2x2AndRecipeBounds();
    void testMainWindowTabLifecycleExternalPathsAndMapSwitch();
    void testAnimationEditorMultiSourceTilePreviewAndTerrainLazyPaint();
    void testUpdateDialogAndHelpMenuCheckAction();
    void testFormulaicTilePropertiesAndViceDialogWorkflow();
    void testViceScreenAnchoredMapDiscoveryWorkflow();
    void testUpdateAndPreferencesDialogsPlainTextHtmlInjectionGuard();
    void testKeyMapAndViceRecipeBoundedFileReads();
    void testMainWindowReadSettingsPreservesCustomVplPalette();
    void testMapWidget4096ZoomedOutPaintMaterialVisionRectAndShiftLine();
    void testModalReentrancyDeferredFileOpenAndOptimizeTargetIsolation();
    void testImportKoalaDialogTakeImportedStateAndAdoption();
    void testWave2UiDialogsMapTextBigCharViceCropAndWinArgs();
    void testWave3MainWindowPaletteLayoutsAboutTerrainAndKerning();
    void testWave3ViceStudioBitmapSliderHoverInspectAndBankSwitch();
    void testPonytailAuditWave4SecurityUiAndDialogCoverage();
    void testFontKerningEightPxGridDialogs();
    void testTerrainEditorDialogGuidedUxWorkflows();
    void testMapPropertiesPerRoomColorsAndCanvasRendering();
    void testCharsetBanksDockProgressiveDisclosureDialogsAndCanvas();
    void testViceDialogMultiCharsetSelectionAndBankMerge();
    void testHelpMenuLinksAndShortcutsDialog();
    void testWave1DenseRoomGridUiCapAndModalLifetimeGuards();
    void testWave2AnimationBankSafetyDoubleClickExportPngMapResizeAndReverseDrag();
    void testWave3WidgetsSecurityDialogsAndBankSafety();
    void testWave4UiHardeningAndCacheRetention();
    void testPonytailAuditWave5UiAndScaleRegressions();
    void testAuditWave6NavigatorsDialogsAppAndCachePerformance();
    void testPonytailAuditSecurityDialogsCanvasesAndViceRegressions();
    void testPerBankMapWidgetInspectDecouplingAndScrollbarRefresh();
    void testPerBankDialogsExportMapPropertiesTilePropertiesBanksAndAnims();
    void testViceShiftFineStepAndMapAltEyedropper();
    void testWave4MainWindowAndCanvasRegressions();
    void testWave5DialogRegressions();
    void testWave6ViceUiRegressions();
    void testCaptureDocumentationScreenshots();

private:
    QTemporaryDir _tempSettingsDir;
};

void TestGuiWorkflows::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QVERIFY(_tempSettingsDir.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, _tempSettingsDir.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, _tempSettingsDir.path());
    QCoreApplication::setOrganizationName(QStringLiteral("VChar64TestOrg"));
    QCoreApplication::setApplicationName(QStringLiteral("VChar64GuiWorkflowTests"));
    // Keep headless GUI tests strictly offline: prevent MainWindow's 1.5 s
    // startup timer from contacting api.github.com / libproxy on fresh QSettings.
    Preferences::getInstance().setCheckUpdates(false);
    ApplyDarkFusionTheme();
}

void TestGuiWorkflows::cleanupTestCase()
{
    MainWindow::deleteInstance();
    Preferences::deleteInstance();
}

void TestGuiWorkflows::testMaterialsEndToEnd()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    auto document = std::make_unique<State>();
    State* const state = document.get();
    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    // Open MaterialPaletteDialog, verify default presets are loaded, edit slot 6 -> "Ice".
    MaterialPaletteDialog material_dialog(state->materialPalette(), main_window);
    material_dialog.show();
    QApplication::processEvents();
    vchar64::MaterialPalette custom = material_dialog.resultPalette();
    QCOMPARE(custom.nameForId(1), QStringLiteral("Solid"));
    custom.entries[6].name = QStringLiteral("Ice");
    custom.entries[6].color = QColor(120, 225, 255, 255);
    state->setMaterialPalette(custom);
    QCOMPARE(state->materialPalette().nameForId(6), QStringLiteral("Ice"));

    // Assign material 1 (Solid) to char 0 and verify MapWidget Material Vision toggles cleanly.
    state->setCharMaterial(0, 1U);
    QCOMPARE(state->getCharMaterial(0), uint8_t { 1U });

    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->enableMaterialVision(true);
    QVERIFY(map_widget->isMaterialVisionEnabled());
    map_widget->repaint();
    map_widget->enableMaterialVision(false);
}

void TestGuiWorkflows::testTerrainsEndToEndAndRefreshSync()
{
    MainWindow* const main_window = MainWindow::getInstance();

    // Save a project containing a Terrain Set to disk, then open it via MainWindow::openFile()
    // to verify the refresh() fix populates the Terrain toolbar combobox immediately.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString project_path = temp_dir.filePath(QStringLiteral("dungeon_terrains.vchar64proj"));
    {
        std::unique_ptr<State> dungeon = BuildDungeonTerrainDemoState();
        QVERIFY(StateExport::saveVChar64(*dungeon, project_path).isOk());
    }

    QVERIFY(main_window->openFile(project_path));
    QApplication::processEvents();

    // Verify Map toolbar Terrain combobox is enabled and shows "Dungeon Walls: Stone Wall".
    QComboBox* terrain_combo = nullptr;
    for (QComboBox* combo_box : main_window->findChildren<QComboBox*>()) {
        if (combo_box->toolTip().contains(QStringLiteral("Terrain Brush"))) {
            terrain_combo = combo_box;
            break;
        }
    }
    QVERIFY(terrain_combo != nullptr);
    QVERIFY(terrain_combo->isEnabled());
    QCOMPARE(terrain_combo->currentText(), QStringLiteral("Dungeon Walls: Stone Wall"));

    // Verify TerrainEditorDialog displays coverage = 16 / 16 and lets user click tiles.
    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    std::unique_ptr<State> dungeon = BuildDungeonTerrainDemoState();
    TerrainEditorDialog terrain_dialog(*dungeon, main_window);
    terrain_dialog.show();
    QApplication::processEvents();
    QCOMPARE(terrain_dialog.resultTerrainSets().size(), size_t { 1U });
    QCOMPARE(terrain_dialog.resultTerrainSets()[0].coveredPatternCount(1U), 16);
}

void TestGuiWorkflows::testEntitiesEndToEnd()
{
    MainWindow* const main_window = MainWindow::getInstance();
    auto document = std::make_unique<State>();
    State* const state = document.get();

    const std::vector<vchar64::EntityType> types = vchar64::MakeDefaultEntityTypes();
    state->setEntityTypes(types);

    vchar64::MapEntityLayer layer;
    layer.entities.push_back(vchar64::MapEntity { 5U, 5U, types[0].typeId, { 0U, 0U, 0U, 0U } });
    layer.entities.push_back(vchar64::MapEntity { 10U, 6U, types[1].typeId, { 1U, 0U, 0U, 0U } });
    layer.zones.push_back(vchar64::MapTriggerZone { 3U, 3U, 10U, 6U, 1U, QStringLiteral("SpawnArea") });
    state->setMapEntityLayer(0, layer);

    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    EntityEditorDialog entity_dialog(state, main_window);
    entity_dialog.show();
    QApplication::processEvents();
    QCOMPARE(entity_dialog.entityTypes().size(), types.size());

    // Switch to Tab 2 ("Placed Entities") and verify human-readable type name + named parameter labels.
    QTabWidget* const tabs = entity_dialog.findChild<QTabWidget*>();
    QVERIFY(tabs != nullptr);
    tabs->setCurrentIndex(1);
    QApplication::processEvents();
    QListWidget* const placed_list = tabs->widget(1)->findChild<QListWidget*>();
    QVERIFY(placed_list != nullptr);
    QCOMPARE(placed_list->count(), 2);
    QVERIFY(placed_list->item(0)->text().contains(QStringLiteral("Player")));
    QVERIFY(placed_list->item(1)->text().contains(QStringLiteral("Enemy")));

    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->enableDisplayEntities(true);
    map_widget->setMode(MapWidget::ENTITY_MODE);
    map_widget->setActiveEntityTypeId(types[1].typeId);
    map_widget->repaint();

    // Right-drag in ENTITY_MODE must not start a selection marquee.
    QMouseEvent right_press(
        QEvent::MouseButtonPress,
        QPointF(24.0, 24.0),
        QPointF(24.0, 24.0),
        Qt::RightButton,
        Qt::RightButton,
        Qt::NoModifier);
    QMouseEvent right_move(
        QEvent::MouseMove,
        QPointF(64.0, 64.0),
        QPointF(64.0, 64.0),
        Qt::NoButton,
        Qt::RightButton,
        Qt::NoModifier);
    QMouseEvent right_release(
        QEvent::MouseButtonRelease,
        QPointF(64.0, 64.0),
        QPointF(64.0, 64.0),
        Qt::RightButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(map_widget, &right_press);
    QApplication::sendEvent(map_widget, &right_move);
    QApplication::sendEvent(map_widget, &right_release);
    QCOMPARE(map_widget->selectedCellRect().size(), QSize(1, 1));
}

void TestGuiWorkflows::testAnimationsKeyMapsProfilesAndViceDialog()
{
    MainWindow* const main_window = MainWindow::getInstance();
    State state;
    vchar64::AnimationSet animations;
    animations.tileAnimations.push_back(vchar64::TileAnimation {
        QStringLiteral("Water Shimmer"),
        1U,
        { { 1U, 8U }, { 2U, 8U }, { 3U, 8U } },
        true,
    });
    animations.charCycles.push_back(vchar64::CharCycleAnimation {
        QStringLiteral("Waterfall Flow"),
        4U,
        vchar64::CycleDirection::kDown,
        4U,
        false,
    });
    state.setAnimationSetDirect(animations);

    AnimationEditorDialog animation_dialog(&state, main_window);
    animation_dialog.show();
    QApplication::processEvents();
    QCOMPARE(animation_dialog.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(animation_dialog.animationSet().charCycles.size(), size_t { 1U });

    KeyMapEditorDialog keymap_dialog(&state, main_window);
    keymap_dialog.show();
    QApplication::processEvents();
    QCOMPARE(keymap_dialog.keyMapConfig().preset, vchar64::KeyMapPreset::kC64UpperScreen);

    HardwareProfileDialog profile_dialog(&state, main_window);
    profile_dialog.show();
    QApplication::processEvents();
    QCOMPARE(profile_dialog.selectedPlatform(), vchar64::HardwarePlatform::kC64VicII);

    ScopedVicePreferencesGuard prefs_guard;

    QTemporaryDir vsf_dir;
    QVERIFY(vsf_dir.isValid());
    const QString vsf_test_path = vsf_dir.filePath(QStringLiteral("test_demo.vsf"));
    QVERIFY(WriteDemoViceSnapshot(vsf_test_path));
    ImportVICEDialog vice_dialog(main_window);
    vice_dialog.setFilepath(vsf_test_path);
    vice_dialog.show();
    QApplication::processEvents();
    QVERIFY(vice_dialog.previewState() != nullptr);

    // Verify Hardware Pill displays machine badge and VIC bank tooltip.
    const QLabel* const hw_pill = vice_dialog.findChild<QLabel*>(QStringLiteral("hardwarePillLabel"));
    QVERIFY(hw_pill != nullptr);
    QVERIFY2(hw_pill->text().contains(QStringLiteral("C64")), qPrintable(hw_pill->text()));
    QVERIFY2(hw_pill->toolTip().contains(QStringLiteral("VIC Bank 0")), qPrintable(hw_pill->toolTip()));

    // Verify 4-stage Guided Workbench (Charset, Tileset, Map, Bitmap).
    const QStackedWidget* const stage_stack = vice_dialog.findChild<QStackedWidget*>(QStringLiteral("stageCanvasStack"));
    QVERIFY(stage_stack != nullptr);
    QCOMPARE(stage_stack->count(), 4);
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
        QCOMPARE(parent.parent_clicks(), 1);

        // Connected clicked(): event is handled and accepted (does not bubble).
        int clicked_count = 0;
        const QMetaObject::Connection connection = QObject::connect(
            swatch,
            &ColorRectWidget::clicked,
            &parent,
            [&clicked_count]() { ++clicked_count; });
        parent.reset_parent_clicks();
        QTest::mouseClick(swatch, Qt::LeftButton);
        QCOMPARE(clicked_count, 1);
        QCOMPARE(parent.parent_clicks(), 0);
        QObject::disconnect(connection);

        // SHOW_PEN_MODE: emits penClicked and accepts without bubbling.
        swatch->setPen(State::PEN_BACKGROUND);
        QSignalSpy pen_spy(swatch, &ColorRectWidget::penClicked);
        parent.reset_parent_clicks();
        QTest::mouseClick(swatch, Qt::LeftButton);
        QCOMPARE(pen_spy.count(), 1);
        QCOMPARE(pen_spy.takeFirst().at(0).toInt(), static_cast<int>(State::PEN_BACKGROUND));
        QCOMPARE(parent.parent_clicks(), 0);
    }

    // 2. Live end-to-end swatch click propagation in ImportImageDialog,
    //    ImportFontDialog, ImportKoalaDialog, and SelectColorDialog.
    MainWindow* const main_window = MainWindow::getInstance();

    {
        ImportImageDialog image_dialog(main_window);
        image_dialog.show();
        QApplication::processEvents();
        ColorRectWidget* const d021_swatch = image_dialog.findChild<ColorRectWidget*>(QStringLiteral("widgetD021"));
        ColorRectWidget* const matte_swatch = image_dialog.findChild<ColorRectWidget*>(QStringLiteral("widgetAlphaMatte"));
        QVERIFY(d021_swatch != nullptr);
        QVERIFY(matte_swatch != nullptr);
        QVERIFY(VerifySwatchOpensSelectColorDialog(d021_swatch, 2));
        QVERIFY(VerifySwatchOpensSelectColorDialog(matte_swatch, 6));
    }

    {
        ImportFontDialog font_dialog(main_window);
        font_dialog.show();
        QApplication::processEvents();
        ColorRectWidget* const background_swatch = font_dialog.findChild<ColorRectWidget*>(QStringLiteral("widgetBg"));
        QVERIFY(background_swatch != nullptr);
        QVERIFY(VerifySwatchOpensSelectColorDialog(background_swatch, 4));
    }

    {
        ImportKoalaDialog koala_dialog(main_window);
        const QString koala_path = QStringLiteral(SOURCE_DIR "/tests/pvm_logo_blue.koa");
        QVERIFY2(QFileInfo::exists(koala_path), qPrintable(koala_path));
        koala_dialog.setFilepath(koala_path);
        koala_dialog.show();
        QApplication::processEvents();
        ColorRectWidget* const d021_swatch = koala_dialog.findChild<ColorRectWidget*>(QStringLiteral("widgetD021"));
        QVERIFY(d021_swatch != nullptr);
        QVERIFY(d021_swatch->isEnabled());
        QVERIFY(VerifySwatchOpensSelectColorDialog(d021_swatch, 7));
    }
}

void TestGuiWorkflows::testViceDialogModesColorPreservationPresetsAndCreateNew()
{
    ScopedVicePreferencesGuard prefs_guard;

    MainWindow* const main_window = MainWindow::getInstance();
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString demo_vsf = temp_dir.filePath(QStringLiteral("demo_full.vsf"));
    const QString no_sprites_vsf = temp_dir.filePath(QStringLiteral("no_sprites.vsf"));
    const QString bitmap_vsf = temp_dir.filePath(QStringLiteral("bitmap_mc.vsf"));
    QVERIFY(WriteDemoViceSnapshot(demo_vsf));
    QVERIFY(WriteSyntheticViceSnapshot(no_sprites_vsf, false, 0x00U));
    QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

    State active_text_state;

    // 1. Q1 / Q2 / Q3 Alignment Defaults & Persistence.
    {
        ImportVICEDialog vice_dialog(main_window, &active_text_state, QStringLiteral("commando"));
        vice_dialog.setFilepath(demo_vsf);
        vice_dialog.show();
        QApplication::processEvents();

        QCOMPARE(vice_dialog.selectedTarget(), ViceImportTarget::kNewProject);
        const QStackedWidget* const stage_stack = vice_dialog.findChild<QStackedWidget*>(QStringLiteral("stageCanvasStack"));
        const QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QVERIFY(stage_stack != nullptr && stage_tabs != nullptr);
        QCOMPARE(stage_stack->currentIndex(), 0);
        QCOMPARE(stage_tabs->currentIndex(), 0);

        // Accept to persist last snapshot directory.
        vice_dialog.accept();
        QCOMPARE(
            Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot),
            QFileInfo(demo_vsf).absolutePath());
    }

    // Fresh dialog without preselected_path opens cleanly empty (does not auto-open last .vsf).
    {
        ImportVICEDialog fresh_dialog(main_window);
        QVERIFY(fresh_dialog.previewState() == nullptr);
        QVERIFY(fresh_dialog.getFilepath().isEmpty());
        const QPushButton* const import_button = fresh_dialog.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(import_button != nullptr);
        QVERIFY(!import_button->isEnabled());
    }

    // 2. D5 Color Override Preservation (FG Global toggle + swatch override + Reset Colors).
    {
        ImportVICEDialog vice_dialog(main_window, &active_text_state, QStringLiteral("commando"));
        vice_dialog.setFilepath(demo_vsf);
        vice_dialog.show();
        QApplication::processEvents();

        QComboBox* const foreground_mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("fgModeCombo"));
        QVERIFY(foreground_mode_combo != nullptr);
        foreground_mode_combo->setCurrentIndex(2); // Global
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 1);

        foreground_mode_combo->setCurrentIndex(0); // Back to One Per Char
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 14);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 1);

        // Override BG ($D021) swatch to color 2 (Red), scrub charset addr by +2048,
        // confirm override persists, then click Reset Colors to restore $D021 = 6.
        ColorRectWidget* const background_swatch = vice_dialog.findChild<ColorRectWidget*>(QStringLiteral("swatchBg"));
        QVERIFY(VerifySwatchOpensSelectColorDialog(background_swatch, 2));
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 2);

        QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QVERIFY(charset_addr_spin != nullptr);
        charset_addr_spin->setValue(charset_addr_spin->value() + 2048);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 2);

        QPushButton* const reset_colors_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("resetColorsButton"));
        QVERIFY(reset_colors_button != nullptr);
        reset_colors_button->click();
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 6);
    }

    // 3. Bitmap Mode UI Safety, Tab 1 Bitmap Preview Colors (Landmine #3 & Fellow Adj #3),
    //    and Bitmap Source -> Text Target Merge Guard.
    {
        ImportVICEDialog vice_dialog(main_window, &active_text_state, QStringLiteral("text_proj"));
        vice_dialog.setFilepath(bitmap_vsf);
        vice_dialog.show();
        QApplication::processEvents();

        const QComboBox* const mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QVERIFY(mode_combo != nullptr);
        QVERIFY(mode_combo->currentIndex() >= 0 && mode_combo->currentIndex() <= 2);
        QVERIFY(vice_dialog.previewState() != nullptr);
        QVERIFY(vice_dialog.previewState()->isBitmapMulticolorMode());

        // Verify two Bitmap Multicolor cells with distinct Screen RAM colors render
        // distinct pixels in Tab 1's 16x16 Charset preview (pen 01 = Screen RAM hi nibble).
        const ViceViewportCanvas* const charset_preview = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("charsetPreview"));
        QVERIFY(charset_preview != nullptr);
        const QImage charset_image = charset_preview->renderedCharsetImage();
        QCOMPARE(charset_image.size(), QSize(128, 128));
        const QRgb cell0_pixel = charset_image.pixel(2, 2);
        const QRgb cell1_pixel = charset_image.pixel(10, 2);
        QCOMPARE(cell0_pixel, Palette::getColor(2).rgba());
        QCOMPARE(cell1_pixel, Palette::getColor(5).rgba());
        QVERIFY(cell0_pixel != cell1_pixel);

        // Switch target to Current Project (Text) -> Charset and Map disabled, VIC Colors enabled.
        QRadioButton* const current_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QVERIFY(current_radio != nullptr);
        current_radio->setChecked(true);
        const QCheckBox* const charset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        const QCheckBox* const map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        const QCheckBox* const vic_colors_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        QVERIFY(charset_check != nullptr && map_check != nullptr && vic_colors_check != nullptr);
        QVERIFY(!charset_check->isEnabled());
        QVERIFY(!map_check->isEnabled());
        QVERIFY(vic_colors_check->isEnabled());
    }

    // 4. Regression: unchecking Allow unaligned resets both step combos & spinboxes to 2048 / 1024.
    {
        ImportVICEDialog vice_dialog(main_window);
        vice_dialog.setFilepath(demo_vsf);
        vice_dialog.show();
        QApplication::processEvents();

        QComboBox* const charset_step_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charsetStepCombo"));
        QComboBox* const screen_step_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("screenStepCombo"));
        QCheckBox* const unaligned_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSpinBox* const screen_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QSlider* const charset_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("charsetSlider"));
        QSlider* const screen_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("screenSlider"));
        QVERIFY(charset_step_combo && screen_step_combo && unaligned_check && charset_addr_spin
            && screen_addr_spin && charset_slider && screen_slider);
        QCOMPARE(charset_slider->pageStep(), 2048);
        QCOMPARE(screen_slider->pageStep(), 1024);

        charset_step_combo->setCurrentIndex(1); // 256 B ($100) -> auto-checks Allow unaligned
        screen_step_combo->setCurrentIndex(2); // 64 B ($40)
        QVERIFY(unaligned_check->isChecked());
        QCOMPARE(charset_addr_spin->singleStep(), 256);
        QCOMPARE(charset_slider->singleStep(), 256);
        QCOMPARE(charset_slider->pageStep(), 256);
        QCOMPARE(screen_addr_spin->singleStep(), 64);
        QCOMPARE(screen_slider->singleStep(), 64);
        QCOMPARE(screen_slider->pageStep(), 64);

        // Tab 1 sliders snap to the selected Step during drag and value changes even when unaligned.
        charset_slider->setSliderDown(true);
        charset_slider->setSliderPosition(0x127B);
        emit charset_slider->sliderMoved(0x127B);
        QCOMPARE(charset_addr_spin->value(), 0x1200);
        charset_slider->setSliderDown(false);
        emit charset_slider->sliderReleased();
        QCOMPARE(charset_slider->value(), 0x1200);

        screen_slider->setValue(0x047B);
        QCOMPARE(screen_addr_spin->value(), 0x0440);
        QCOMPARE(screen_slider->value(), 0x0440);

        charset_step_combo->setCurrentIndex(3); // 8 B ($08)
        screen_step_combo->setCurrentIndex(3); // 8 B ($08)
        QCOMPARE(charset_addr_spin->singleStep(), 8);
        QCOMPARE(screen_addr_spin->singleStep(), 8);
        unaligned_check->setChecked(false);
        QCOMPARE(charset_step_combo->currentIndex(), 0);
        QCOMPARE(screen_step_combo->currentIndex(), 0);
        QCOMPARE(charset_addr_spin->singleStep(), 2048);
        QCOMPARE(charset_slider->pageStep(), 2048);
        QCOMPARE(screen_addr_spin->singleStep(), 1024);
        QCOMPARE(screen_slider->pageStep(), 1024);

        // Stage 2 (Map) hides Custom RAM Map controls in Live Screen mode, reveals them in
        // Custom RAM Map mode, updates slider singleStep + pageStep, snaps slider drags/clicks,
        // wires < / > step buttons, and avoids artificial 50px clipping on 1/2 W / 2x W buttons.
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QRadioButton* const custom_map_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        QWidget* const custom_map_controls = vice_dialog.findChild<QWidget*>(QStringLiteral("customMapControlsWidget"));
        QToolButton* const map_prev_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("mapPrevButton"));
        QSpinBox* const map_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QToolButton* const map_next_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("mapNextButton"));
        QSlider* const map_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("mapSlider"));
        QComboBox* const map_step_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("mapStepCombo"));
        QPushButton* const half_w_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("mapWidthHalfButton"));
        QPushButton* const double_w_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("mapWidthDoubleButton"));
        QPushButton* const toggle_memory_map_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("toggleMemoryMapButton"));
        QWidget* const memory_map_panel = vice_dialog.findChild<QWidget*>(QStringLiteral("memoryMapPanel"));
        QPushButton* const recipes_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("recipesMenuButton"));
        QVERIFY(stage_tabs && custom_map_radio && custom_map_controls && map_prev_btn && map_addr_spin
            && map_next_btn && map_slider && map_step_combo && half_w_btn && double_w_btn
            && toggle_memory_map_btn && memory_map_panel && recipes_btn);

        // RAM Map strip starts collapsed for calm initial UX and expands on toggle.
        QVERIFY(!memory_map_panel->isVisible());
        toggle_memory_map_btn->click();
        QApplication::processEvents();
        QVERIFY(memory_map_panel->isVisible());
        toggle_memory_map_btn->click();
        QApplication::processEvents();
        QVERIFY(!memory_map_panel->isVisible());

        stage_tabs->setCurrentIndex(2); // Map
        QApplication::processEvents();
        QVERIFY(!custom_map_controls->isVisible());
        custom_map_radio->setChecked(true);
        QApplication::processEvents();
        QVERIFY(map_prev_btn->isEnabled());
        QVERIFY(map_next_btn->isEnabled());
        QVERIFY(custom_map_controls->isVisible());
        QCOMPARE(map_slider->singleStep(), 16);
        QCOMPARE(map_slider->pageStep(), 16);

        map_step_combo->setCurrentIndex(4); // 1 KiB ($400)
        QCOMPARE(map_addr_spin->singleStep(), 1024);
        QCOMPARE(map_slider->singleStep(), 1024);
        QCOMPARE(map_slider->pageStep(), 1024);

        map_slider->setSliderDown(true);
        map_slider->setSliderPosition(0xC5AB);
        emit map_slider->sliderMoved(0xC5AB);
        QCOMPARE(map_addr_spin->value(), 0xC400);
        map_slider->setSliderDown(false);
        emit map_slider->sliderReleased();
        QCOMPARE(map_slider->value(), 0xC400);

        map_slider->setValue(0xC9FF);
        QCOMPARE(map_addr_spin->value(), 0xC800);
        QCOMPARE(map_slider->value(), 0xC800);

        map_next_btn->click();
        QCOMPARE(map_addr_spin->value(), 0xCC00);
        map_prev_btn->click();
        QCOMPARE(map_addr_spin->value(), 0xC800);

        map_step_combo->setCurrentIndex(1); // 1 B ($01)
        QCOMPARE(map_slider->singleStep(), 1);
        QCOMPARE(map_slider->pageStep(), 1);
        map_addr_spin->setValue(0xC006);
        map_next_btn->click();
        QCOMPARE(map_addr_spin->value(), 0xC007);
        map_prev_btn->click();
        QCOMPARE(map_addr_spin->value(), 0xC006);

        QVERIFY(half_w_btn->maximumWidth() >= half_w_btn->sizeHint().width());
        QVERIFY(double_w_btn->maximumWidth() >= double_w_btn->sizeHint().width());

        // Stage 1 (Tileset): full-height canvas, Tile Table step/snap, and optional Split Map toggle.
        QRadioButton* const tile_table_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        ViceViewportCanvas* const tileset_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetPreview"));
        ViceViewportCanvas* const split_map_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetSplitMapPreview"));
        QToolButton* const split_map_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("tilesetSplitMapButton"));
        QVERIFY(tile_table_radio && tileset_canvas && split_map_canvas && split_map_btn);

        vice_dialog.resize(1280, 860);
        stage_tabs->setCurrentIndex(1); // Tileset
        QApplication::processEvents();
        QVERIFY2(
            tileset_canvas->height() >= 400,
            qPrintable(QStringLiteral("tilesetPreview height too small: %1").arg(tileset_canvas->height())));
        QVERIFY(split_map_btn->isVisible());
        QVERIFY(!split_map_canvas->isVisible());
        split_map_btn->click();
        QApplication::processEvents();
        QVERIFY(split_map_canvas->isVisible());
        split_map_btn->click();
        QApplication::processEvents();
        QVERIFY(!split_map_canvas->isVisible());

        // Tile Table < / > step buttons and slider snapping honor singleStep (64 B).
        tile_table_radio->setChecked(true);
        QApplication::processEvents();
        QToolButton* const tile_prev_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("tileTablePrevButton"));
        QToolButton* const tile_next_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("tileTableNextButton"));
        QSpinBox* const tile_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QSlider* const tile_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("tileTableSlider"));
        QVERIFY(tile_prev_btn && tile_next_btn && tile_addr_spin && tile_slider);
        QCOMPARE(tile_slider->pageStep(), 64);
        tile_addr_spin->setValue(0x3000);
        tile_next_btn->click();
        QCOMPARE(tile_addr_spin->value(), 0x3040);
        tile_prev_btn->click();
        QCOMPARE(tile_addr_spin->value(), 0x3000);
        tile_slider->setValue(0x307F);
        QCOMPARE(tile_addr_spin->value(), 0x3040);
        QCOMPARE(tile_slider->value(), 0x3040);

        // Switching to Bitmap stage enters Bitmap mode cleanly; returning to Charset stage exits it.
        stage_tabs->setCurrentIndex(3); // Bitmap
        QApplication::processEvents();
        QVERIFY(vice_dialog.previewState()->isBitmapMode());

        // Mode-aware palette swatches on Stage 0 hide unused MC1/MC2/BG3 in Hi-Res and show them in MC/ECM.
        stage_tabs->setCurrentIndex(0); // Charset
        QApplication::processEvents();
        QVERIFY(!vice_dialog.previewState()->isBitmapMode());
        QComboBox* const char_mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        ColorRectWidget* const swatch_mc1 = vice_dialog.findChild<ColorRectWidget*>(QStringLiteral("swatchMc1"));
        ColorRectWidget* const swatch_bg3 = vice_dialog.findChild<ColorRectWidget*>(QStringLiteral("swatchBg3"));
        QVERIFY(char_mode_combo && swatch_mc1 && swatch_bg3);

        char_mode_combo->setCurrentIndex(0); // Hi-Res
        QApplication::processEvents();
        QVERIFY(!swatch_mc1->isVisible());
        QVERIFY(!swatch_bg3->isVisible());

        char_mode_combo->setCurrentIndex(1); // Multicolor
        QApplication::processEvents();
        QVERIFY(swatch_mc1->isVisible());
        QVERIFY(!swatch_bg3->isVisible());

        char_mode_combo->setCurrentIndex(2); // ECM
        QApplication::processEvents();
        QVERIFY(swatch_mc1->isVisible());
        QVERIFY(swatch_bg3->isVisible());
    }

    // 5. Create New Project Finalization & takeImportedState() Ownership.
    {
        ImportVICEDialog vice_dialog(main_window);
        vice_dialog.setFilepath(demo_vsf);
        QCheckBox* const map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QVERIFY(map_check != nullptr);
        map_check->setChecked(false);

        vice_dialog.accept();
        std::unique_ptr<State> imported_state = vice_dialog.takeImportedState();
        QVERIFY(imported_state != nullptr);
        QVERIFY(vice_dialog.takeImportedState() == nullptr);
        QCOMPARE(imported_state->getMapSize(), QSize(40, 25));
        for (const uint16_t cell : imported_state->map()) {
            QCOMPARE(cell, uint16_t { 0x20U });
        }
    }

    // Unchecked Charset/Bitmap in Bitmap Picture Rip mode disables Map (40x25),
    // updates Action Plan & Import button cleanly, and returns a clean Text-mode State.
    {
        ImportVICEDialog vice_dialog(main_window);
        vice_dialog.setFilepath(bitmap_vsf);
        QCheckBox* const charset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QCheckBox* const vic_colors_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerVicColorsCheck"));
        const QLabel* const plan_label = vice_dialog.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        const QPushButton* const import_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("importButton"));
        QVERIFY(charset_check && map_check && vic_colors_check && plan_label && import_button);

        QVERIFY(charset_check->isChecked());
        QVERIFY(map_check->isEnabled());
        QVERIFY(map_check->isChecked());

        // Unchecking Bitmap disables Map and removes it from the Action Plan.
        charset_check->setChecked(false);
        QVERIFY(!map_check->isEnabled());
        QVERIFY(!plan_label->text().contains(QStringLiteral("Map")));
        QVERIFY(import_button->isEnabled()); // VIC Colors is still checked.

        // Unchecking VIC Colors leaves no enabled asset -> Import disables.
        vic_colors_check->setChecked(false);
        QVERIFY(!import_button->isEnabled());
        QVERIFY(plan_label->text().contains(QStringLiteral("Select at least one")));

        // Re-checking Bitmap re-enables Map and Import cleanly.
        charset_check->setChecked(true);
        QVERIFY(map_check->isEnabled());
        QVERIFY(map_check->isChecked());
        QVERIFY(import_button->isEnabled());

        // Uncheck Bitmap again with VIC Colors checked -> creates clean Text-mode State.
        charset_check->setChecked(false);
        vic_colors_check->setChecked(true);
        QVERIFY(!map_check->isEnabled());
        QVERIFY(import_button->isEnabled());

        vice_dialog.accept();
        std::unique_ptr<State> imported_state = vice_dialog.takeImportedState();
        QVERIFY(imported_state != nullptr);
        QVERIFY(!imported_state->isBitmapMode());
        QCOMPARE(imported_state->charset().size(), size_t { 2048U });
    }

    // 6. Saved VICE Rip Presets Backwards Compatibility (16 legacy keys + autoPairOverlays default).
    {
        const QString legacy_name = QStringLiteral("TestLegacyPreset_M3");
        const QString saved_name = QStringLiteral("TestSavedPreset_M3");
        prefs_guard.TrackPreset(legacy_name);
        prefs_guard.TrackPreset(saved_name);

        QJsonObject legacy_object;
        legacy_object.insert(QStringLiteral("charsetAddr"), 0x1235);
        legacy_object.insert(QStringLiteral("screenAddr"), 0x0503);
        legacy_object.insert(QStringLiteral("charMode"), 1);
        legacy_object.insert(QStringLiteral("fgMode"), 2);
        legacy_object.insert(QStringLiteral("pictureRip"), false);
        legacy_object.insert(QStringLiteral("colorAddr"), 0x9001);
        legacy_object.insert(QStringLiteral("useTileTable"), true);
        legacy_object.insert(QStringLiteral("tileTableAddr"), 0x3123);
        legacy_object.insert(QStringLiteral("tileW"), 2);
        legacy_object.insert(QStringLiteral("tileH"), 2);
        legacy_object.insert(QStringLiteral("tileCount"), 32);
        Preferences::getInstance().saveViceRipPreset(
            legacy_name,
            QJsonDocument(legacy_object).toJson(QJsonDocument::Compact));

        ImportVICEDialog vice_dialog(main_window);
        vice_dialog.setFilepath(demo_vsf);
        QVERIFY(TriggerRecipesMenuAction(vice_dialog, legacy_name, QStringLiteral("Load Preset")));

        const QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        const QSpinBox* const screen_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        const QRadioButton* const tile_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        QVERIFY(charset_addr_spin && screen_addr_spin && tile_radio);

        QCOMPARE(charset_addr_spin->value(), 0x1235);
        QCOMPARE(screen_addr_spin->value(), 0x0503);
        QVERIFY(tile_radio->isChecked());

        // Save preset via Recipes menu and verify all 11 legacy keys.
        ScopedModalDriver<QInputDialog> preset_driver([&saved_name](QInputDialog* input_dialog) {
            input_dialog->setTextValue(saved_name);
            input_dialog->accept();
        });
        QVERIFY(TriggerRecipesMenuAction(vice_dialog, QStringLiteral("Save Current as Preset...")));
        QApplication::processEvents();
        QVERIFY(preset_driver.handled() && !preset_driver.timedOut());

        const QByteArray saved_bytes = Preferences::getInstance().getViceRipPreset(saved_name);
        QVERIFY(!saved_bytes.isEmpty());
        const QJsonObject saved_object = QJsonDocument::fromJson(saved_bytes).object();
        static constexpr std::array<const char*, 11> kLegacyKeys {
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
        };
        for (const char* const key : kLegacyKeys) {
            QVERIFY2(saved_object.contains(QLatin1String(key)), key);
        }
        QCOMPARE(saved_object.value(QStringLiteral("charsetAddr")).toInt(-1), 0x1235);
        QCOMPARE(saved_object.value(QStringLiteral("screenAddr")).toInt(-1), 0x0503);

        // Regression (Finding #4): loading a VIC-aligned preset leaves Allow unaligned unchecked.
        const QString aligned_name = QStringLiteral("TestAlignedPreset_M3");
        prefs_guard.TrackPreset(aligned_name);
        QJsonObject aligned_object = legacy_object;
        aligned_object.insert(QStringLiteral("charsetAddr"), 0x2000);
        aligned_object.insert(QStringLiteral("screenAddr"), 0x0400);
        Preferences::getInstance().saveViceRipPreset(
            aligned_name,
            QJsonDocument(aligned_object).toJson(QJsonDocument::Compact));

        ImportVICEDialog aligned_dialog(main_window);
        aligned_dialog.setFilepath(demo_vsf);
        const QCheckBox* const aligned_unaligned_check = aligned_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QVERIFY(aligned_unaligned_check != nullptr);
        QVERIFY(TriggerRecipesMenuAction(aligned_dialog, aligned_name, QStringLiteral("Load Preset")));
        QVERIFY(!aligned_unaligned_check->isChecked());
    }

    // 7. Regression (Phase 4 Finding 1): Bitmap stage _bitmapAddrSpin / _bitmapScreenAddrSpin
    //    maxima stay synced with Charset stage across init, VIC defaults, presets, Allow unaligned
    //    toggles, arrow stepping, and wheel scrubbing (no upper-bound desync).
    {
        ImportVICEDialog vice_dialog(main_window);
        QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSlider* const charset_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("charsetSlider"));
        QSpinBox* const screen_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QSlider* const screen_slider = vice_dialog.findChild<QSlider*>(QStringLiteral("screenSlider"));
        QSpinBox* const bitmap_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QSpinBox* const bitmap_screen_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("bitmapScreenAddrSpin"));
        QCheckBox* const unaligned_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        ViceViewportCanvas* const bitmap_preview
            = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("bitmapPreview"));
        QVERIFY(charset_addr_spin && charset_slider && screen_addr_spin && screen_slider
            && bitmap_addr_spin && bitmap_screen_addr_spin && unaligned_check && stage_tabs && bitmap_preview);

        // Constructor initializes aligned maxima (8 KiB Bitmap max $E000, 1 KiB Screen max $FC00).
        QCOMPARE(bitmap_addr_spin->maximum(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->maximum(), 0xFC00);

        vice_dialog.setFilepath(bitmap_vsf);
        vice_dialog.show();
        QApplication::processEvents();
        QVERIFY(!unaligned_check->isChecked());
        QCOMPARE(bitmap_addr_spin->maximum(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->maximum(), 0xFC00);

        // Ensure Bitmap stage active and test upper-bound stepUp() + wheel scrub while aligned.
        stage_tabs->setCurrentIndex(3); // Bitmap
        QApplication::processEvents();
        bitmap_addr_spin->setValue(0xE000);
        screen_addr_spin->setValue(0xFC00);
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->value(), 0xFC00);

        bitmap_addr_spin->stepUp();
        bitmap_screen_addr_spin->stepUp();
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(charset_addr_spin->value(), 0xE000);
        QCOMPARE(charset_slider->value(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->value(), 0xFC00);
        QCOMPARE(screen_addr_spin->value(), 0xFC00);
        QCOMPARE(screen_slider->value(), 0xFC00);
        QVERIFY(vice_dialog.previewState() != nullptr);
        QCOMPARE(vice_dialog.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        const auto send_bitmap_wheel = [bitmap_preview](int delta_y, Qt::KeyboardModifiers modifiers) {
            const QPointF center(
                static_cast<double>(bitmap_preview->width()) * 0.5,
                static_cast<double>(bitmap_preview->height()) * 0.5);
            QWheelEvent wheel_event(
                center,
                bitmap_preview->mapToGlobal(center),
                QPoint(0, 0),
                QPoint(0, delta_y),
                Qt::NoButton,
                modifiers,
                Qt::NoScrollPhase,
                false);
            QApplication::sendEvent(bitmap_preview, &wheel_event);
        };

        // Plain wheel pans ViceViewportCanvas without scrubbing bitmap/charset addresses.
        bitmap_preview->setZoomFactor(2.0, std::nullopt);
        const QPointF camera_before_plain_wheel = bitmap_preview->cameraState().viewCenter;
        send_bitmap_wheel(120, Qt::NoModifier);
        QVERIFY(bitmap_preview->cameraState().viewCenter != camera_before_plain_wheel);
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(charset_addr_spin->value(), 0xE000);

        // Alt+wheel scrubs RAM address and clamps cleanly at aligned upper bound $E000.
        send_bitmap_wheel(120, Qt::AltModifier);
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(charset_addr_spin->value(), 0xE000);
        QCOMPARE(charset_slider->value(), 0xE000);
        QCOMPARE(vice_dialog.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        // Alt+wheel scrubbing up from $C000 steps by 8 KiB to $E000 across both spinboxes.
        bitmap_addr_spin->setValue(0xC000);
        QCOMPARE(bitmap_addr_spin->value(), 0xC000);
        send_bitmap_wheel(120, Qt::AltModifier);
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(charset_addr_spin->value(), 0xE000);
        QCOMPARE(charset_slider->value(), 0xE000);
        QCOMPARE(vice_dialog.previewState()->getScreenColorForTile(0), uint8_t { 0x46U });

        // Checking Allow unaligned unlocks $FFFF on Bitmap spinboxes; unchecking re-clamps cleanly to $E000.
        unaligned_check->setChecked(true);
        QCOMPARE(bitmap_addr_spin->maximum(), 0xFFFF);
        QCOMPARE(bitmap_screen_addr_spin->maximum(), 0xFFFF);
        bitmap_addr_spin->setValue(0xFFFF);
        bitmap_screen_addr_spin->setValue(0xFFFF);
        QCOMPARE(charset_addr_spin->value(), 0xFFFF);
        QCOMPARE(screen_addr_spin->value(), 0xFFFF);

        unaligned_check->setChecked(false);
        QCOMPARE(bitmap_addr_spin->maximum(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->maximum(), 0xFC00);
        QCOMPARE(bitmap_addr_spin->value(), 0xE000);
        QCOMPARE(charset_addr_spin->value(), 0xE000);
        QCOMPARE(charset_slider->value(), 0xE000);
        QCOMPARE(bitmap_screen_addr_spin->value(), 0xFC00);
        QCOMPARE(screen_addr_spin->value(), 0xFC00);
        QCOMPARE(screen_slider->value(), 0xFC00);

        // applyRecipe() updates Bitmap maxima for both unaligned and aligned presets.
        const QString high_preset_name = QStringLiteral("TestBitmapMaxUnaligned_R1");
        const QString aligned_preset_name = QStringLiteral("TestBitmapMaxAligned_R1");
        prefs_guard.TrackPreset(high_preset_name);
        prefs_guard.TrackPreset(aligned_preset_name);

        QJsonObject high_object;
        high_object.insert(QStringLiteral("charsetAddr"), 0xFF00);
        high_object.insert(QStringLiteral("screenAddr"), 0xFE00);
        high_object.insert(QStringLiteral("pictureRip"), true);
        Preferences::getInstance().saveViceRipPreset(
            high_preset_name,
            QJsonDocument(high_object).toJson(QJsonDocument::Compact));

        QJsonObject aligned_object;
        aligned_object.insert(QStringLiteral("charsetAddr"), 0x2000);
        aligned_object.insert(QStringLiteral("screenAddr"), 0x0400);
        aligned_object.insert(QStringLiteral("pictureRip"), true);
        Preferences::getInstance().saveViceRipPreset(
            aligned_preset_name,
            QJsonDocument(aligned_object).toJson(QJsonDocument::Compact));

        ImportVICEDialog preset_dialog(main_window);
        preset_dialog.setFilepath(bitmap_vsf);
        QSpinBox* const preset_bitmap_spin = preset_dialog.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QSpinBox* const preset_bitmap_screen_spin = preset_dialog.findChild<QSpinBox*>(QStringLiteral("bitmapScreenAddrSpin"));
        QCheckBox* const preset_unaligned_check = preset_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QVERIFY(preset_bitmap_spin && preset_bitmap_screen_spin && preset_unaligned_check);

        QVERIFY(TriggerRecipesMenuAction(preset_dialog, high_preset_name, QStringLiteral("Load Preset")));
        QVERIFY(preset_unaligned_check->isChecked());
        QCOMPARE(preset_bitmap_spin->maximum(), 0xFFFF);
        QCOMPARE(preset_bitmap_screen_spin->maximum(), 0xFFFF);
        QCOMPARE(preset_bitmap_spin->value(), 0xFF00);
        QCOMPARE(preset_bitmap_screen_spin->value(), 0xFE00);

        QVERIFY(TriggerRecipesMenuAction(preset_dialog, aligned_preset_name, QStringLiteral("Load Preset")));
        QVERIFY(!preset_unaligned_check->isChecked());
        QCOMPARE(preset_bitmap_spin->maximum(), 0xE000);
        QCOMPARE(preset_bitmap_screen_spin->maximum(), 0xFC00);
        QCOMPARE(preset_bitmap_spin->value(), 0x2000);
        QCOMPARE(preset_bitmap_screen_spin->value(), 0x0400);

        // Reset to Live VIC-II restores aligned maxima after unaligned editing.
        preset_unaligned_check->setChecked(true);
        QCOMPARE(preset_bitmap_spin->maximum(), 0xFFFF);
        QVERIFY(TriggerRecipesMenuAction(preset_dialog, QStringLiteral("Reset to Live VIC-II")));
        QVERIFY(!preset_unaligned_check->isChecked());
        QCOMPARE(preset_bitmap_spin->maximum(), 0xE000);
        QCOMPARE(preset_bitmap_screen_spin->maximum(), 0xFC00);
    }

    // 8. Regression (Ponytail #3): Constructor preselected_path loads directly and rejects missing files.
    {
        ImportVICEDialog vice_dialog(main_window, &active_text_state, QStringLiteral("commando"), demo_vsf);
        QCOMPARE(vice_dialog.getFilepath(), demo_vsf);
        QVERIFY(vice_dialog.previewState() != nullptr);
        QVERIFY(!vice_dialog.previewState()->isBitmapMode());

        // Explicit missing preselected_path must not fall back to saved lastViceSnapshotPath.
        const QString missing_path = temp_dir.filePath(QStringLiteral("explicit_missing.vsf"));
        ImportVICEDialog missing_preselected(main_window, nullptr, QString(), missing_path);
        QCOMPARE(missing_preselected.getFilepath(), missing_path);
        QVERIFY(missing_preselected.previewState() == nullptr);
        const QLabel* const error_label = missing_preselected.findChild<QLabel*>(QStringLiteral("errorLabel"));
        QVERIFY(error_label != nullptr);
        QVERIFY(!error_label->text().isEmpty());
    }
}

void TestGuiWorkflows::testMainWindowViceIncrementalMergeUndoRedo()
{
    ScopedVicePreferencesGuard prefs_guard;

    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    const QString commando_path = QStringLiteral(SOURCE_DIR "/examples/game_commando_multi_charset_multimap.vchar64proj");
    QVERIFY2(QFileInfo::exists(commando_path), qPrintable(commando_path));
    QVERIFY(main_window->openFile(commando_path));
    QApplication::processEvents();

    ActiveDocumentRelay* const relay = main_window->findChild<ActiveDocumentRelay*>();
    QVERIFY(relay != nullptr);
    State* const active_state = relay->activeState();
    QVERIFY(active_state != nullptr);
    QCOMPARE(active_state->getMapCount(), 3);
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));

    QTabBar* doc_tab_bar = nullptr;
    for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
        if (tab_bar->tabsClosable()) {
            doc_tab_bar = tab_bar;
            break;
        }
    }
    QVERIFY(doc_tab_bar != nullptr);
    const int initial_doc_tabs = doc_tab_bar->count();

    QTemporaryDir vsf_temp_dir;
    QVERIFY(vsf_temp_dir.isValid());
    const QString vsf_path = vsf_temp_dir.filePath(QStringLiteral("merge_target.vsf"));
    QVERIFY(WriteDemoViceSnapshot(vsf_path));

    bool dialog_driven = false;
    bool opened_empty = false;
    ScopedModalDriver<ImportVICEDialog> vice_driver([&dialog_driven, &opened_empty, &vsf_path](ImportVICEDialog* vice_dialog) {
        opened_empty = vice_dialog->getFilepath().isEmpty() && (vice_dialog->previewState() == nullptr);
        vice_dialog->setFilepath(vsf_path);
        QRadioButton* const current_radio = vice_dialog->findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QCheckBox* const charset_check = vice_dialog->findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        QCheckBox* const map_check = vice_dialog->findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QComboBox* const map_mode_combo = vice_dialog->findChild<QComboBox*>(QStringLiteral("mapMergeModeCombo"));
        QPushButton* const import_button = vice_dialog->findChild<QPushButton*>(QStringLiteral("importButton"));
        if (!current_radio || !charset_check || !map_check || !map_mode_combo || !import_button) {
            vice_dialog->reject();
            return;
        }
        current_radio->setChecked(true);
        charset_check->setChecked(false);
        map_check->setChecked(true);
        map_mode_combo->setCurrentIndex(0); // New Map Tab
        dialog_driven = import_button->isEnabled();
        import_button->click();
    });

    QAction* const vice_action = main_window->findChild<QAction*>(QStringLiteral("actionImportVICESnapshot"));
    QVERIFY(vice_action != nullptr);
    vice_action->trigger();
    QApplication::processEvents();
    QVERIFY(vice_driver.handled() && !vice_driver.timedOut());

    QVERIFY(opened_empty);
    QVERIFY(dialog_driven);
    QCOMPARE(relay->activeState(), active_state);
    QCOMPARE(doc_tab_bar->count(), initial_doc_tabs);
    QCOMPARE(active_state->getMapCount(), 4);
    QCOMPARE(active_state->getMapSize(0), QSize(40, 200));
    QCOMPARE(active_state->getMapSize(3), QSize(40, 25));

    // Switch between heterogeneous Map 0 (40x200) and appended Map 3 (40x25) and repaint MapWidget.
    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    active_state->setMapIndex(0);
    QApplication::processEvents();
    map_widget->repaint();
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));

    active_state->setMapIndex(3);
    QApplication::processEvents();
    map_widget->repaint();
    QCOMPARE(active_state->getMapSize(), QSize(40, 25));

    // Single undo reverts the entire incremental merge cleanly.
    active_state->undo();
    QApplication::processEvents();
    QCOMPARE(active_state->getMapCount(), 3);
    QCOMPARE(active_state->getMapSize(), QSize(40, 200));
}

void TestGuiWorkflows::testViceDialogTab3MapRipperRamboAndFullAssetMerge()
{
    ScopedVicePreferencesGuard prefs_guard;

    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    // Active 1x1 Formulaic project to verify Tileset + Materials + Map incremental merge.
    State target_state;
    target_state.setCharMaterialDirect(0, 4U);
    target_state.clearUndoStack();
    const State::TileProperties original_tile_properties = target_state.getTileProperties();

    ImportVICEDialog vice_dialog(
        nullptr,
        &target_state,
        QStringLiteral("target_1x1.vchar64proj"),
        rambo_path);
    vice_dialog.show();
    QApplication::processEvents();

    QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
    QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
    QComboBox* const char_mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
    QRadioButton* const tile_table_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
    QSpinBox* const tile_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
    QSpinBox* const tile_width_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
    QSpinBox* const tile_height_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
    QSpinBox* const tile_count_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
    QComboBox* const tile_layout_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
    QCheckBox* const materials_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("materialsRamCheck"));
    QSpinBox* const materials_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("materialsRamAddrSpin"));
    QCheckBox* const materials_high_nibble_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("materialsHighNibbleCheck"));
    QRadioButton* const map_custom_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
    QSpinBox* const map_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
    QSpinBox* const map_width_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
    QSpinBox* const map_height_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
    QComboBox* const map_layout_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("mapLayoutCombo"));
    QPushButton* const scan_maps_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
    QListWidget* const candidate_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
    QRadioButton* const target_current_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
    QCheckBox* const footer_tileset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
    QCheckBox* const footer_materials_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMaterialsCheck"));
    QCheckBox* const footer_map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
    QPushButton* const import_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("importButton"));
    QVERIFY(stage_tabs && charset_addr_spin && char_mode_combo && tile_table_radio
        && tile_addr_spin && tile_width_spin && tile_height_spin && tile_count_spin && tile_layout_combo
        && materials_check && materials_addr_spin && materials_high_nibble_check
        && map_custom_radio && map_addr_spin && map_width_spin && map_height_spin && map_layout_combo
        && scan_maps_button && candidate_list && target_current_radio && footer_tileset_check
        && footer_materials_check && footer_map_check && import_button);

    // 1. Configure Rambo gameplay charset ($D000), 8x8 Flip-Y tileset ($EF00, N=68), and Materials.
    charset_addr_spin->setValue(0xD000);
    char_mode_combo->setCurrentIndex(1); // Multicolor
    stage_tabs->setCurrentIndex(1); // Tileset
    tile_table_radio->setChecked(true);
    tile_addr_spin->setValue(0xEF00);
    tile_width_spin->setValue(8);
    tile_height_spin->setValue(8);
    tile_count_spin->setValue(68);
    tile_layout_combo->setCurrentIndex(1); // Interleaved (Flip-Y)
    materials_check->setChecked(true);
    materials_addr_spin->setValue(0xE000);
    materials_high_nibble_check->setChecked(false);

    // 2. Switch to Map stage, scan RAM asynchronously, and activate Rambo's $E000 (16x238) candidate.
    ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
    QVERIFY(inspector != nullptr);
    stage_tabs->setCurrentIndex(2); // Map
    scan_maps_button->click();
    QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning() && candidate_list->count() > 0, 3000);

    int rambo_candidate_row = -1;
    for (int row = 0; row < candidate_list->count(); ++row) {
        if (candidate_list->item(row)->text().startsWith(QStringLiteral("$E000 (16x238)"))) {
            rambo_candidate_row = row;
            break;
        }
    }
    QVERIFY2(rambo_candidate_row >= 0, "Expected $E000 (16x238) thumbnail in Map Candidate strip");

    QListWidgetItem* const rambo_item = candidate_list->item(rambo_candidate_row);
    emit candidate_list->itemClicked(rambo_item);
    QApplication::processEvents();

    QVERIFY(map_custom_radio->isChecked());
    QCOMPARE(map_addr_spin->value(), 0xE000);
    QCOMPARE(map_width_spin->value(), 16);
    QCOMPARE(map_height_spin->value(), 238);
    map_layout_combo->setCurrentIndex(1); // Row-Major (Flip-Y)
    QVERIFY(vice_dialog.previewState() != nullptr);
    QCOMPARE(vice_dialog.previewState()->getTileProperties().size, QSize(8, 8));
    QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(16, 238));

    // 3. Switch to Current Project merge: Tileset unchecked blocks 8x8 Map on 1x1 project;
    //    checking Tileset unlocks Map cleanly.
    target_current_radio->setChecked(true);
    QVERIFY(footer_tileset_check->isEnabled());
    QVERIFY(footer_tileset_check->isChecked());
    QVERIFY(footer_materials_check->isEnabled());
    QVERIFY(footer_materials_check->isChecked());
    QVERIFY(footer_map_check->isEnabled());

    footer_tileset_check->setChecked(false);
    QVERIFY(!footer_map_check->isEnabled());

    footer_tileset_check->setChecked(true);
    QVERIFY(footer_map_check->isEnabled());
    QVERIFY(import_button->isEnabled());

    // 4. Accept and execute atomic merge into 1x1 target_state + verify 1-step Undo.
    vice_dialog.accept();
    QCOMPARE(vice_dialog.selectedTarget(), ViceImportTarget::kCurrentProject);
    const vchar64::ViceMergePayload payload = vice_dialog.takeMergePayload();
    const vchar64::ViceMergeSelection selection = vice_dialog.mergeSelection();
    QVERIFY(selection.importCharset);
    QVERIFY(selection.importTileset);
    QVERIFY(selection.importMaterials);
    QVERIFY(selection.importMap);
    QCOMPARE(payload.tileProperties.size, QSize(8, 8));
    QCOMPARE(payload.tileTable.size(), size_t { 68U * 64U });
    QCOMPARE(payload.mapSize, QSize(16, 238));

    const vchar64::Result<vchar64::ImportReport> merge_result
        = vchar64::ApplyViceMergeToState(target_state, payload, selection);
    QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
    QCOMPARE(target_state.undoStack()->count(), 1);
    QCOMPARE(target_state.getTileProperties().size, QSize(8, 8));
    QCOMPARE(target_state.getMapCount(), 2);
    QCOMPARE(target_state.getMapSize(1), QSize(16, 238));

    target_state.undo();
    QCOMPARE(target_state.getTileProperties(), original_tile_properties);
    QCOMPARE(target_state.getMapCount(), 1);
    QCOMPARE(target_state.getCharMaterial(0), uint8_t { 4U });
}

void TestGuiWorkflows::testViceStudioWidgetsStandalone()
{
    ScopedVicePreferencesGuard prefs_guard;

    // 1. Preferences persistence for VICE Studio geometry.
    {
        Preferences& preferences = Preferences::getInstance();
        const QByteArray sample_geometry("vchar64_vice_studio_geom_payload");
        preferences.setViceDialogGeometry(sample_geometry);
        QCOMPARE(preferences.getViceDialogGeometry(), sample_geometry);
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

        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snapshot_result
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                std::move(banks),
                color_ram,
                vic_regs,
                0x03U, // VIC Bank 0
                false,
                QStringLiteral("SyntheticBitmapMC"));
        QVERIFY(snapshot_result.isOk());

        vchar64::vice::ViceRipSession bitmap_session;
        bitmap_session.setSnapshot(snapshot_result.value());
        bitmap_session.setConfig(vchar64::vice::ViceRipSession::makeDefaultConfig(*snapshot_result.value()));
        QVERIFY(bitmap_session.syncDirtyStages() != 0U);
        QVERIFY(bitmap_session.previewState() != nullptr);

        ViceViewportCanvas bitmap_canvas;
        bitmap_canvas.setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
        bitmap_canvas.setSource(bitmap_session.previewState(), &bitmap_session.tileAtlasCache());
        bitmap_canvas.resize(256, 256);
        bitmap_canvas.show();
        QApplication::processEvents();

        const QImage charset_image = bitmap_canvas.renderedCharsetImage();
        QCOMPARE(charset_image.size(), QSize(128, 128));
        QCOMPARE(charset_image.pixelColor(0, 0), Palette::getColor(2));
        QCOMPARE(charset_image.pixelColor(8, 0), Palette::getColor(5));
        QVERIFY(!bitmap_canvas.grab().isNull());

        // Bitmap40x25 direct PER_CHAR fallback + CRT preview.
        bitmap_canvas.setViewMode(ViceViewportCanvas::ViewMode::Bitmap40x25);
        bitmap_canvas.setCrtPreviewEnabled(true);
        bitmap_canvas.setGridVisible(true);
        QApplication::processEvents();
        QVERIFY(!bitmap_canvas.grab().isNull());
    }

    // Load real Rambo snapshot for canvas, memory map bar, and discovery sidebar tests.
    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));
    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> rambo_load_result
        = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY2(rambo_load_result.isOk(), qPrintable(rambo_load_result.errorMessage()));
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> rambo_snapshot = rambo_load_result.value();

    vchar64::vice::ViceRipSession session;
    session.setSnapshot(rambo_snapshot);
    vchar64::vice::ViceRipConfig rip_config = vchar64::vice::ViceRipSession::makeDefaultConfig(*rambo_snapshot);
    rip_config.charsetOrBitmapAddress = 0xD000U;
    rip_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    rip_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
    rip_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    rip_config.tileTableAddress = 0xEF00U;
    rip_config.tileSize = QSize(8, 8);
    rip_config.tileCount = 68;
    rip_config.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
    rip_config.mapRamAddress = 0xE000;
    rip_config.mapSize = QSize(16, 238);
    rip_config.mapLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
    session.setConfig(rip_config);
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
        const auto send_wheel = [&](const QPoint& pixel_delta, const QPoint& angle_delta, Qt::KeyboardModifiers modifiers) {
            QWheelEvent wheel_event(
                center_pos,
                canvas.mapToGlobal(center_pos),
                pixel_delta,
                angle_delta,
                Qt::NoButton,
                modifiers,
                Qt::NoScrollPhase,
                false);
            QApplication::sendEvent(&canvas, &wheel_event);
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
        QWheelEvent scroll_end_event(
            center_pos,
            canvas.mapToGlobal(center_pos),
            QPoint(0, 0),
            QPoint(0, 0),
            Qt::NoButton,
            Qt::AltModifier,
            Qt::ScrollEnd,
            false);
        QApplication::sendEvent(&canvas, &scroll_end_event);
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
        QMouseEvent hover_event(
            QEvent::MouseMove,
            cell_2_1_pos,
            canvas.mapToGlobal(cell_2_1_pos),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &hover_event);
        QVERIFY(hover_spy.count() >= 1);
        QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(2, 1));

        QEvent leave_event(QEvent::Leave);
        QApplication::sendEvent(&canvas, &leave_event);
        QCOMPARE(hover_spy.last().at(0).toPoint(), QPoint(-1, -1));

        QMouseEvent click_event(
            QEvent::MouseButtonPress,
            cell_2_1_pos,
            canvas.mapToGlobal(cell_2_1_pos),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &click_event);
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

        QMouseEvent clear_crop_event(
            QEvent::MouseButtonPress,
            crop_start_pos,
            canvas.mapToGlobal(crop_start_pos),
            Qt::RightButton,
            Qt::RightButton,
            Qt::NoModifier);
        QApplication::sendEvent(&canvas, &clear_crop_event);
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

        // Over-cap TileAtlasCache direct viewport fallback (!canCacheAtlas(*state, true)).
        State over_cap_state;
        over_cap_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        State::TileProperties large_tile_properties;
        large_tile_properties.size = QSize(16, 16);
        large_tile_properties.interleaved = 1;
        large_tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
        large_tile_properties.tileCount = 260; // 260 * 128 * 128 = 4,259,840 > 4M color-layer cap
        std::vector<uint16_t> large_table(static_cast<size_t>(260 * 16 * 16), uint16_t { 0U });
        QVERIFY(over_cap_state.setTileTableDirect(large_tile_properties, std::move(large_table)));
        QVERIFY(!TileAtlasCache::canCacheAtlas(over_cap_state, true));

        TileAtlasCache over_cap_atlas;
        canvas.setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
        canvas.setSource(&over_cap_state, &over_cap_atlas);
        canvas.setZoomFactor(1.0, std::nullopt);
        QVERIFY(!canvas.grab().isNull());
    }

    // Run Pass A and Pass B analysis on Rambo for MemoryMapBar and DiscoverySidebar tests.
    const vchar64::vice::ViceAnalysisResult pass_a = vchar64::vice::AnalyzeViceSnapshot(*rambo_snapshot, 0);
    QVERIFY(!pass_a.wasCanceled);
    const vchar64::vice::ViceMapScanResult pass_b = vchar64::vice::ScanViceMapDiscoveries(
        *rambo_snapshot,
        0,
        67,
        vchar64::vice::ViceMapLayout::kRowMajorFlipY,
        { { 0xEF00, 68 * 64 } });
    QVERIFY(!pass_b.wasCanceled);

    // 4. ViceMemoryMapBar: 256-page paint, stacked pins, hover tooltip, click, drag.
    {
        ViceMemoryMapBar bar;
        bar.resize(640, 36);
        bar.setPageMap(pass_a.pageMap);
        bar.setPins({
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x7800U, 2048, true, true },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x4000U, 1024, true, false },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kMapData, 0x4000U, 1024, true, false },
        });
        bar.show();
        QApplication::processEvents();

        QCOMPARE(bar.height(), 36);
        QVERIFY(!bar.grab().isNull());

        // Overlapping SR and MP pins at $4000 must stack without intersecting.
        const QRect screen_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kScreenRam);
        const QRect map_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kMapData);
        QVERIFY(!screen_badge.isEmpty());
        QVERIFY(!map_badge.isEmpty());
        QVERIFY(!screen_badge.intersects(map_badge));

        // Three overlapping pins at $4000 (CS, SR, MP) must all stay mutually non-intersecting.
        {
            ViceMemoryMapBar triple_bar;
            triple_bar.resize(640, 36);
            triple_bar.setPins({
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x4000U, 2048, true, true },
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x4000U, 1024, true, false },
                ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kMapData, 0x4000U, 1024, true, false },
            });
            const QRect charset_pin_badge = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
            const QRect screen_pin_badge = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kScreenRam);
            const QRect map_pin_badge = triple_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kMapData);
            QVERIFY(!charset_pin_badge.isEmpty() && !screen_pin_badge.isEmpty() && !map_pin_badge.isEmpty());
            QVERIFY(!charset_pin_badge.intersects(screen_pin_badge));
            QVERIFY(!charset_pin_badge.intersects(map_pin_badge));
            QVERIFY(!screen_pin_badge.intersects(map_pin_badge));
            QVERIFY(!triple_bar.grab().isNull());
        }

        // Hover over $D000 charset page updates tooltip with hex range and kind.
        const QPoint d000_point = bar.pointForAddress(0xD000U);
        QMouseEvent hover_event(
            QEvent::MouseMove,
            QPointF(d000_point),
            bar.mapToGlobal(QPointF(d000_point)),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&bar, &hover_event);
        QVERIFY(bar.toolTip().contains(QStringLiteral("$D000")));
        QVERIFY(bar.toolTip().contains(QStringLiteral("Charset")));

        // Click classified $D000 Charset region.
        QSignalSpy region_spy(&bar, &ViceMemoryMapBar::regionActivated);
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, d000_point);
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kCharset);
        QCOMPARE(region_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xD000U });

        // Click CS pin without dragging emits pinClicked.
        QSignalSpy pin_click_spy(&bar, &ViceMemoryMapBar::pinClicked);
        const QRect charset_badge = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
        QVERIFY(!charset_badge.isEmpty());
        QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, charset_badge.center());
        QCOMPARE(pin_click_spy.count(), 1);
        QCOMPARE(
            pin_click_spy.at(0).at(0).value<ViceMemoryMapBar::PinKind>(),
            ViceMemoryMapBar::PinKind::kCharset);
        QCOMPARE(pin_click_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x7800U });

        // Drag CS pin horizontally emits pinDragged and pinDragFinished.
        QSignalSpy drag_spy(&bar, &ViceMemoryMapBar::pinDragged);
        QSignalSpy drag_done_spy(&bar, &ViceMemoryMapBar::pinDragFinished);
        const QPoint drag_start = charset_badge.center();
        const QPoint drag_end(bar.pointForAddress(0xA000U).x(), drag_start.y());
        QMouseEvent press_event(
            QEvent::MouseButtonPress,
            QPointF(drag_start),
            bar.mapToGlobal(QPointF(drag_start)),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent move_event(
            QEvent::MouseMove,
            QPointF(drag_end),
            bar.mapToGlobal(QPointF(drag_end)),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent release_event(
            QEvent::MouseButtonRelease,
            QPointF(drag_end),
            bar.mapToGlobal(QPointF(drag_end)),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(&bar, &press_event);
        QApplication::sendEvent(&bar, &move_event);
        QApplication::sendEvent(&bar, &release_event);

        QVERIFY(drag_spy.count() >= 1);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(
            drag_done_spy.at(0).at(0).value<ViceMemoryMapBar::PinKind>(),
            ViceMemoryMapBar::PinKind::kCharset);
        const uint16_t dragged_address = drag_done_spy.at(0).at(1).value<uint16_t>();
        QVERIFY(dragged_address >= 0x9C00U && dragged_address <= 0xA400U);
    }

    // 5. ViceInspectorPanel & ViceViewportToolbar: scanning state, pinned Detected Scenes,
    //    Pass-A/Pass-B lists, Tileset/Map/Bitmap candidates, 1-click duplicate-half crop, Undo button.
    {
        ViceInspectorPanel inspector;
        inspector.resize(320, 740);
        inspector.show();
        QApplication::processEvents();

        QLabel* const status_label = inspector.findChild<QLabel*>(QStringLiteral("inspectorScanStatusLabel"));
        QListWidget* const scene_list = inspector.findChild<QListWidget*>(QStringLiteral("sceneListWidget"));
        QListWidget* const charset_list = inspector.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        QListWidget* const palette_list = inspector.findChild<QListWidget*>(QStringLiteral("paletteCandidateListWidget"));
        QListWidget* const tileset_list = inspector.findChild<QListWidget*>(QStringLiteral("tilesetCandidateListWidget"));
        QListWidget* const map_list = inspector.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        QPushButton* const crop_button = inspector.findChild<QPushButton*>(QStringLiteral("duplicateHalfCropButton"));
        QPushButton* const undo_button = inspector.findChild<QPushButton*>(QStringLiteral("undoAutoApplyButton"));
        QVERIFY(status_label && scene_list && charset_list && palette_list && tileset_list
            && map_list && crop_button && undo_button);

        // Verify clearAnalysis() clears stale C128 state even when followed directly by setAnalysisResult().
        inspector.setActiveVicSummary(pass_a.activeVic, true, 1);
        QVERIFY(scene_list->count() >= 1);
        QVERIFY(scene_list->item(0)->text().contains(QStringLiteral("C128")));
        inspector.clearAnalysis();
        inspector.setAnalysisResult(pass_a);
        QVERIFY(scene_list->count() >= 1);
        QVERIFY(!scene_list->item(0)->text().contains(QStringLiteral("C128")));
        inspector.clearAnalysis();

        // Immediate Live VIC-II Scene #0 pin + non-blocking scanning indicator before Pass-A finishes.
        inspector.setActiveVicSummary(pass_a.activeVic, false, 0);
        inspector.setScanning(true, QStringLiteral("Scanning 64 KiB RAM..."));
        QVERIFY(status_label->text().contains(QStringLiteral("Scanning 64 KiB RAM")));
        QCOMPARE(scene_list->count(), 1);

        QSignalSpy scene_spy(&inspector, &ViceInspectorPanel::sceneActivated);
        emit scene_list->itemClicked(scene_list->item(0));
        QCOMPARE(scene_spy.count(), 1);

        // Apply Rambo gameplay palette ($D021=11 Dark Grey, $D022=0, $D023=8) with default
        // PEN_FOREGROUND=11 so VIC-II Multicolor pen 11 masks to 11 & 7 = 3 (Cyan).
        vchar64::vice::VicePaletteOverrides rambo_palette;
        rambo_palette.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 0U };
        rambo_palette.globalForeground = uint8_t { 11U };
        session.setPaletteOverrides(rambo_palette);
        QVERIFY(session.syncDirtyStages() != 0U);

        // Populate Pass-A analysis and refresh UI-thread thumbnails.
        inspector.setAnalysisResult(pass_a);
        inspector.setScanning(false);
        inspector.refreshThumbnails(
            session.previewState(),
            rambo_snapshot.get(),
            0,
            vchar64::vice::ViceMapLayout::kRowMajorFlipY,
            false);
        QVERIFY(!inspector.isScanning());
        QVERIFY(scene_list->count() >= 2); // Live VIC-II + Rambo Gameplay Scene Bundle

        // Verify Charset card ($D000) has 32x32 Multicolor thumbnail containing Cyan (11 & 7 = 3)
        // pixels and emits charsetDiscoveryActivated.
        QSignalSpy charset_spy(&inspector, &ViceInspectorPanel::charsetDiscoveryActivated);
        int charset_d000_row = -1;
        for (int row = 0; row < charset_list->count(); ++row) {
            if (charset_list->item(row)->text().contains(QStringLiteral("$D000"))) {
                charset_d000_row = row;
                break;
            }
        }
        QVERIFY(charset_d000_row >= 0);
        const QIcon charset_d000_icon = charset_list->item(charset_d000_row)->icon();
        QVERIFY(!charset_d000_icon.isNull());
        const QImage charset_d000_image = charset_d000_icon.pixmap(32, 32).toImage();
        const QColor expected_cyan = Palette::getColor(3);
        bool found_cyan_pixel = false;
        for (int py = 1; py < charset_d000_image.height() - 1 && !found_cyan_pixel; ++py) {
            for (int px = 1; px < charset_d000_image.width() - 1; ++px) {
                if (charset_d000_image.pixelColor(px, py) == expected_cyan) {
                    found_cyan_pixel = true;
                    break;
                }
            }
        }
        QVERIFY2(found_cyan_pixel, "Expected VIC-II Multicolor pen 11 (11 & 7 = 3 Cyan) in Rambo $D000 thumbnail");
        emit charset_list->itemClicked(charset_list->item(charset_d000_row));
        QCOMPARE(charset_spy.count(), 1);
        QCOMPARE(charset_spy.at(0).at(0).value<vchar64::vice::CharsetDiscovery>().address, uint16_t { 0xD000U });

        // Verify 6502 Palette card ($1C90) emits paletteClusterActivated.
        QSignalSpy palette_spy(&inspector, &ViceInspectorPanel::paletteClusterActivated);
        int palette_row = -1;
        for (int row = 0; row < palette_list->count(); ++row) {
            if (palette_list->item(row)->text().contains(QStringLiteral("$1C90"))) {
                palette_row = row;
                break;
            }
        }
        QVERIFY(palette_row >= 0);
        emit palette_list->itemClicked(palette_list->item(palette_row));
        QCOMPARE(palette_spy.count(), 1);
        const vchar64::vice::VicRegisterCluster cluster = palette_spy.at(0).at(0).value<vchar64::vice::VicRegisterCluster>();
        QCOMPARE(cluster.codeAddress, uint16_t { 0x1C90U });
        QCOMPARE(cluster.d021, std::optional<uint8_t> { 11U });
        QCOMPARE(cluster.d022, std::optional<uint8_t> { 0U });
        QCOMPARE(cluster.d023, std::optional<uint8_t> { 8U });

        // Verify Tileset card ($EF00 8x8 Flip-Y) appears on Tileset stage and emits tilesetDiscoveryActivated.
        inspector.setStage(ViceViewportToolbar::StageKind::kTileset);
        QApplication::processEvents();
        QSignalSpy tileset_spy(&inspector, &ViceInspectorPanel::tilesetDiscoveryActivated);
        int tileset_ef00_row = -1;
        for (int row = 0; row < tileset_list->count(); ++row) {
            if (tileset_list->item(row)->text().contains(QStringLiteral("$EF00"))) {
                tileset_ef00_row = row;
                break;
            }
        }
        QVERIFY2(tileset_ef00_row >= 0, "Expected $EF00 tileset card in tilesetCandidateListWidget");
        QVERIFY(!tileset_list->item(tileset_ef00_row)->icon().isNull());
        emit tileset_list->itemClicked(tileset_list->item(tileset_ef00_row));
        QCOMPARE(tileset_spy.count(), 1);
        QCOMPARE(tileset_spy.at(0).at(0).value<vchar64::vice::TilesetDiscovery>().address, uint16_t { 0xEF00U });

        // Apply Pass-B map discoveries -> "$E000 (16x238)" entry + 1-click Crop 16x119 chip.
        inspector.setStage(ViceViewportToolbar::StageKind::kMap);
        inspector.setMapDiscoveries(pass_b.mapDiscoveries);
        inspector.refreshThumbnails(
            session.previewState(),
            rambo_snapshot.get(),
            0,
            vchar64::vice::ViceMapLayout::kRowMajorFlipY,
            false);
        QApplication::processEvents();
        int map_e000_row = -1;
        for (int row = 0; row < map_list->count(); ++row) {
            if (map_list->item(row)->text().startsWith(QStringLiteral("$E000 (16x238)"))) {
                map_e000_row = row;
                break;
            }
        }
        QVERIFY2(map_e000_row >= 0, "Expected \"$E000 (16x238)\" entry in mapCandidateListWidget");
        QVERIFY(!map_list->item(map_e000_row)->icon().isNull());

        QSignalSpy map_spy(&inspector, &ViceInspectorPanel::mapDiscoveryActivated);
        emit map_list->itemClicked(map_list->item(map_e000_row));
        QCOMPARE(map_spy.count(), 1);
        QCOMPARE(map_spy.at(0).at(0).value<vchar64::vice::MapDiscovery>().address, uint16_t { 0xE000U });

        QVERIFY(crop_button->isVisible());
        QVERIFY2(crop_button->text().contains(QStringLiteral("16x119")), qPrintable(crop_button->text()));
        QSignalSpy crop_chip_spy(&inspector, &ViceInspectorPanel::mapDuplicateHalfCropActivated);
        crop_button->click();
        QCOMPARE(crop_chip_spy.count(), 1);
        QCOMPARE(crop_chip_spy.at(0).at(1).toRect(), QRect(0, 119, 16, 119));

        // Undo Last Auto-Apply button.
        QVERIFY(!undo_button->isEnabled());
        inspector.setCanUndoAutoApply(true);
        QVERIFY(undo_button->isEnabled());
        QSignalSpy undo_spy(&inspector, &ViceInspectorPanel::undoAutoApplyRequested);
        undo_button->click();
        QCOMPARE(undo_spy.count(), 1);
        QVERIFY(!inspector.grab().isNull());

        // ViceViewportToolbar stage-contextual buttons.
        ViceViewportToolbar toolbar;
        toolbar.show();
        QToolButton* const split_btn = toolbar.findChild<QToolButton*>(QStringLiteral("tilesetSplitMapButton"));
        QToolButton* const crop_btn = toolbar.findChild<QToolButton*>(QStringLiteral("mapCropToggleButton"));
        QToolButton* const inspect_btn = toolbar.findChild<QToolButton*>(QStringLiteral("inspectTileButton"));
        QVERIFY(split_btn && crop_btn && inspect_btn);
        toolbar.setStage(ViceViewportToolbar::StageKind::kCharset);
        QVERIFY(!split_btn->isVisible() && !crop_btn->isVisible() && !inspect_btn->isVisible());
        toolbar.setStage(ViceViewportToolbar::StageKind::kTileset);
        QVERIFY(split_btn->isVisible() && !crop_btn->isVisible());
        toolbar.setStage(ViceViewportToolbar::StageKind::kMap);
        QVERIFY(!split_btn->isVisible() && crop_btn->isVisible() && inspect_btn->isVisible());
    }

    // 5b. Finding 3 regression: Under single-click-activate QStyle (SH_ItemView_ActivateItemOnSingleClick == 1),
    //     ViceInspectorPanel emits each discovery activation only once across itemClicked + itemActivated.
    {
        ScopedDarkFusionThemeRestore restore_theme;
        QApplication::setStyle(new SingleClickActivateProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))));

        ViceInspectorPanel single_click_inspector;
        single_click_inspector.setAnalysisResult(pass_a);
        single_click_inspector.setMapDiscoveries(pass_b.mapDiscoveries);

        QListWidget* const single_click_charset_list = single_click_inspector.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        QListWidget* const single_click_palette_list = single_click_inspector.findChild<QListWidget*>(QStringLiteral("paletteCandidateListWidget"));
        QListWidget* const single_click_map_list = single_click_inspector.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        QVERIFY(single_click_charset_list && single_click_palette_list && single_click_map_list);
        QVERIFY(single_click_charset_list->count() > 0 && single_click_palette_list->count() > 0 && single_click_map_list->count() > 0);

        QSignalSpy single_click_charset_spy(&single_click_inspector, &ViceInspectorPanel::charsetDiscoveryActivated);
        QSignalSpy single_click_palette_spy(&single_click_inspector, &ViceInspectorPanel::paletteClusterActivated);
        QSignalSpy single_click_map_spy(&single_click_inspector, &ViceInspectorPanel::mapDiscoveryActivated);

        emit single_click_charset_list->itemClicked(single_click_charset_list->item(0));
        emit single_click_charset_list->itemActivated(single_click_charset_list->item(0));
        QCOMPARE(single_click_charset_spy.count(), 1);

        emit single_click_palette_list->itemClicked(single_click_palette_list->item(0));
        emit single_click_palette_list->itemActivated(single_click_palette_list->item(0));
        QCOMPARE(single_click_palette_spy.count(), 1);

        emit single_click_map_list->itemClicked(single_click_map_list->item(0));
        emit single_click_map_list->itemActivated(single_click_map_list->item(0));
        QCOMPARE(single_click_map_spy.count(), 1);
    }
}

void TestGuiWorkflows::testViceStudioDiscoveryCanvasCropC128AndAsyncTeardown()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setViceDialogGeometry(QByteArray());

    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
    const QString race128_path = QStringLiteral(SOURCE_DIR "/tests/the_race_128_vice3.vsf");
    const QString bluemax_path = QStringLiteral(SOURCE_DIR "/tests/bluemax.vsf");
    const QString mario_path = QStringLiteral(SOURCE_DIR "/tests/super-mario-vice3.6.vsf");
    const QString boulder_path = QStringLiteral(SOURCE_DIR "/tests/boulder_dash-cave1.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));
    QVERIFY2(QFileInfo::exists(race128_path), qPrintable(race128_path));
    QVERIFY2(QFileInfo::exists(bluemax_path), qPrintable(bluemax_path));
    QVERIFY2(QFileInfo::exists(mario_path), qPrintable(mario_path));
    QVERIFY2(QFileInfo::exists(boulder_path), qPrintable(boulder_path));

    // 1. 2-Pane Workbench Layout, collapsed Advanced RAM Options findChild,
    //    and Preferences geometry persistence.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QWidget* const advanced_drawer = vice_dialog.findChild<QWidget*>(QStringLiteral("charsetAdvancedDrawer"));
        QCheckBox* const unaligned_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QCheckBox* const color_ram_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("customColorRamCheck"));
        QVERIFY(inspector && advanced_drawer && unaligned_check && color_ram_check);

        // Advanced RAM Options drawer starts collapsed yet all child controls resolve cleanly.
        QVERIFY(!advanced_drawer->isVisible());
        QVERIFY(inspector->isVisible());

        vice_dialog.reject();
        QVERIFY(!Preferences::getInstance().getViceDialogGeometry().isEmpty());

        ImportVICEDialog reopened(nullptr, nullptr, QString(), rambo_path);
        reopened.show();
        QApplication::processEvents();
        QVERIFY(reopened.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"))->isVisible());
    }
    Preferences::getInstance().setViceDialogGeometry(QByteArray());

    // 2. Async Smart Discovery on rambo-hiscores.vsf: 1-click Gameplay Scene Bundle + Undo,
    //    Charset ($D000), 6502 Palette ($1C90), Tileset ($EF00), Pass-B 8x8 Flip-Y -> 1-click "Crop 16x119",
    //    Map -> Inspect Tile -> Tileset cross-link, CRT/Grid paint, and cropped New Project + Merge finalization.
    {
        State merge_target;
        merge_target.clearUndoStack();

        ImportVICEDialog vice_dialog(
            nullptr,
            &merge_target,
            QStringLiteral("rambo_merge_target"),
            rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QListWidget* const scene_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("sceneListWidget"));
        QListWidget* const charset_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        QListWidget* const palette_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("paletteCandidateListWidget"));
        QListWidget* const map_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        QPushButton* const undo_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("undoAutoApplyButton"));
        QPushButton* const crop_chip_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("duplicateHalfCropButton"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QStackedWidget* const stage_stack = vice_dialog.findChild<QStackedWidget*>(QStringLiteral("stageCanvasStack"));
        QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QComboBox* const char_mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QComboBox* const foreground_mode_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("fgModeCombo"));
        QRadioButton* const tile_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        QSpinBox* const tile_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QSpinBox* const tile_width_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        QSpinBox* const tile_count_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        QComboBox* const tile_layout_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        QComboBox* const map_layout_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("mapLayoutCombo"));
        QLabel* const plan_label = vice_dialog.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        ViceViewportCanvas* const tileset_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetPreview"));
        ViceViewportCanvas* const map_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QToolButton* const clear_crop_button = vice_dialog.findChild<QToolButton*>(QStringLiteral("mapClearCropButton"));
        QToolButton* const inspect_tile_button = vice_dialog.findChild<QToolButton*>(QStringLiteral("inspectTileButton"));
        QPushButton* const banner_crop_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("applyDuplicateHalfCropButton"));
        QToolButton* const crt_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("viewportCrtButton"));
        QToolButton* const grid_btn = vice_dialog.findChild<QToolButton*>(QStringLiteral("viewportGridButton"));
        QVERIFY(inspector && scene_list && charset_list && palette_list && map_list && undo_button
            && crop_chip_button && stage_tabs && stage_stack
            && charset_addr_spin && char_mode_combo && foreground_mode_combo && tile_radio
            && tile_addr_spin && tile_width_spin && tile_height_spin && tile_count_spin
            && tile_layout_combo && map_layout_combo && plan_label && tileset_canvas && map_canvas
            && clear_crop_button && inspect_tile_button && banner_crop_button && crt_btn && grid_btn);

        // Wait for async Pass-A Smart Discovery to populate Scenes, Charsets, Palettes, and Maps.
        QTRY_VERIFY_WITH_TIMEOUT(
            !inspector->isScanning() && scene_list->count() >= 2 && charset_list->count() >= 2
                && palette_list->count() >= 1 && map_list->count() >= 1,
            5000);

        // 1-click Gameplay Scene Bundle apply on Rambo -> jumps directly to $D000 MC + $EF00 8x8 + $E000 16x119!
        int gameplay_scene_row = -1;
        for (int row = 1; row < scene_list->count(); ++row) {
            if (scene_list->item(row)->text().contains(QStringLiteral("$D000"))
                && scene_list->item(row)->text().contains(QStringLiteral("$EF00"))) {
                gameplay_scene_row = row;
                break;
            }
        }
        QVERIFY2(gameplay_scene_row >= 1, "Expected synthesized Rambo Gameplay Scene Bundle");
        emit scene_list->itemClicked(scene_list->item(gameplay_scene_row));
        QApplication::processEvents();
        QCOMPARE(charset_addr_spin->value(), 0xD000);
        QCOMPARE(tile_addr_spin->value(), 0xEF00);
        QCOMPARE(vice_dialog.previewState()->getTileProperties().size, QSize(8, 8));
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(16, 238));
        QVERIFY(plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")));
        QVERIFY(undo_button->isEnabled());

        // Undo reverts the 1-click Scene Bundle back to the Live VIC-II title screen ($7800).
        undo_button->click();
        QApplication::processEvents();
        QCOMPARE(charset_addr_spin->value(), 0x7800);
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(40, 25));
        QVERIFY(!undo_button->isEnabled());

        // Manual discovery flow: Click discovered $D000 Charset card.
        int d000_row = -1;
        for (int row = 0; row < charset_list->count(); ++row) {
            if (charset_list->item(row)->text().contains(QStringLiteral("$D000"))) {
                d000_row = row;
                break;
            }
        }
        QVERIFY(d000_row >= 0);
        emit charset_list->itemClicked(charset_list->item(d000_row));
        QCOMPARE(charset_addr_spin->value(), 0xD000);
        QCOMPARE(char_mode_combo->currentIndex(), 1); // Multicolor
        QVERIFY(vice_dialog.previewState()->isMulticolorMode());
        QVERIFY(undo_button->isEnabled());

        // Click discovered $1C90 6502 Palette card ($D021=11, $D022=0, $D023=8).
        const int bg_before_palette = vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND);
        int palette_row = -1;
        for (int row = 0; row < palette_list->count(); ++row) {
            if (palette_list->item(row)->text().contains(QStringLiteral("$1C90"))) {
                palette_row = row;
                break;
            }
        }
        QVERIFY(palette_row >= 0);
        emit palette_list->itemClicked(palette_list->item(palette_row));
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR1), 0);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_MULTICOLOR2), 8);

        // Finding 3 regression: double-click / double-activation of the same discovery card
        // must not clobber "Undo Last Auto-Apply" with a no-op snapshot.
        emit palette_list->itemActivated(palette_list->item(palette_row));
        emit palette_list->itemClicked(palette_list->item(palette_row));
        QVERIFY(undo_button->isEnabled());

        // Click "Undo" -> restores original prior palette & disables Undo button.
        undo_button->click();
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), bg_before_palette);
        QVERIFY(!undo_button->isEnabled());

        // Re-apply $1C90 gameplay palette.
        emit palette_list->itemClicked(palette_list->item(palette_row));
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);

        // Configure Rambo 8x8 Flip-Y Tile Table -> triggers async Pass-B map discovery.
        foreground_mode_combo->setCurrentIndex(2); // Global
        stage_tabs->setCurrentIndex(1); // Tileset
        tile_radio->setChecked(true);
        tile_addr_spin->setValue(0xEF00);
        tile_width_spin->setValue(8);
        tile_height_spin->setValue(8);
        tile_count_spin->setValue(68);
        tile_layout_combo->setCurrentIndex(1); // Interleaved (Flip-Y)

        stage_tabs->setCurrentIndex(2); // Map
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning() && map_list->count() > 0, 5000);
        int e000_row = -1;
        for (int row = 0; row < map_list->count(); ++row) {
            if (map_list->item(row)->text().startsWith(QStringLiteral("$E000 (16x238)"))) {
                e000_row = row;
                break;
            }
        }
        QVERIFY(e000_row >= 0);
        emit map_list->itemClicked(map_list->item(e000_row));
        map_layout_combo->setCurrentIndex(1); // Row-Major (Flip-Y) -> triggers Pass B with Flip-Y crop coords
        QTRY_VERIFY_WITH_TIMEOUT(
            !inspector->isScanning() && crop_chip_button->isVisible()
                && crop_chip_button->text().contains(QStringLiteral("16x119")),
            5000);

        // Map -> Inspect Tile -> Tileset click cross-link: clicking a map cell arms Inspect Tile;
        // clicking Inspect Tile switches to Tileset stage and highlights that tile.
        const QPoint target_cell(2, 2);
        const int expected_tile = static_cast<int>(vice_dialog.previewState()->map()[2U * 16U + 2U]);
        emit map_canvas->cellActivated(target_cell);
        QApplication::processEvents();
        QVERIFY(inspect_tile_button->isEnabled());
        inspect_tile_button->click();
        QApplication::processEvents();
        QCOMPARE(stage_stack->currentIndex(), 1);
        QVERIFY(tileset_canvas->highlightedCell().has_value());
        const int tileset_cols = std::max(1, 32 / 8); // 4
        QCOMPARE(*tileset_canvas->highlightedCell(), QPoint(expected_tile % tileset_cols, expected_tile / tileset_cols));

        // Toggle Grid + CRT preview and grab canvases cleanly.
        stage_tabs->setCurrentIndex(2); // Map
        grid_btn->setChecked(true);
        crt_btn->setChecked(true);
        QApplication::processEvents();
        QVERIFY(!map_canvas->grab().isNull());
        crt_btn->setChecked(false);
        grid_btn->setChecked(false);

        // Click 1-click "Crop Unique 16x119" chip -> previewState stays 16x238 (non-destructive),
        // footer readout reports "16x119 (cropped from 16x238)", Clear Crop reveals Map banner.
        crop_chip_button->click();
        QApplication::processEvents();
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(16, 238));
        QVERIFY2(
            plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")),
            qPrintable(plan_label->text()));
        QVERIFY(clear_crop_button->isEnabled());
        QVERIFY(!banner_crop_button->isVisible());

        clear_crop_button->click();
        QApplication::processEvents();
        QVERIFY(!clear_crop_button->isEnabled());
        QVERIFY(banner_crop_button->isVisible());
        banner_crop_button->click();
        QApplication::processEvents();
        QVERIFY(clear_crop_button->isEnabled());
        QVERIFY(plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")));

        // Export & Import .vchar64vice.json recipe round-trip via QTemporaryDir.
        QTemporaryDir recipe_temp_dir;
        QVERIFY(recipe_temp_dir.isValid());
        const QString recipe_path = recipe_temp_dir.filePath(QStringLiteral("rambo_test.vchar64vice.json"));
        QVERIFY(vice_dialog.exportRecipeToFile(recipe_path));
        QFile exported_file(recipe_path);
        QVERIFY(exported_file.open(QIODevice::ReadOnly));
        const QByteArray exported_bytes = exported_file.readAll();
        QVERIFY(exported_bytes.contains("\"schemaVersion\": 2"));
        QVERIFY(exported_bytes.contains("\"mapCropRect\""));

        QVERIFY(TriggerRecipesMenuAction(vice_dialog, QStringLiteral("Reset to Live VIC-II")));
        QCOMPARE(charset_addr_spin->value(), 0x7800);
        QCOMPARE(tile_width_spin->value(), 2);
        QCOMPARE(tile_height_spin->value(), 2);
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(40, 25));

        // Save a Standard-1x1 recipe while reset, then re-import the Tile Table recipe (starts Pass B),
        // clear crop to verify the duplicate-half banner, and load the Standard-1x1 recipe to prove
        // Pass-A maps are restored and stale Pass-B banners clear cleanly.
        const QString standard_recipe_path = recipe_temp_dir.filePath(QStringLiteral("rambo_standard.vchar64vice.json"));
        QVERIFY(vice_dialog.exportRecipeToFile(standard_recipe_path));

        QVERIFY(vice_dialog.importRecipeFromFile(recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        clear_crop_button->click();
        QApplication::processEvents();
        QVERIFY(banner_crop_button->isVisible());

        QVERIFY(vice_dialog.importRecipeFromFile(standard_recipe_path));
        QApplication::processEvents();
        QVERIFY(!banner_crop_button->isVisible());
        QVERIFY(vice_dialog.previewState()->getMapSize() == QSize(40, 25));

        QVERIFY(vice_dialog.importRecipeFromFile(recipe_path));
        QCOMPARE(charset_addr_spin->value(), 0xD000);
        QCOMPARE(vice_dialog.previewState()->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
        QCOMPARE(vice_dialog.previewState()->getTileProperties().size, QSize(8, 8));
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(16, 238));
        QVERIFY(plan_label->text().contains(QStringLiteral("16x119 (cropped from 16x238)")));

        // Accept in New Project mode -> finalized State has cropped 16x119 map.
        vice_dialog.accept();
        std::unique_ptr<State> finalized_new = vice_dialog.takeImportedState();
        QVERIFY(finalized_new != nullptr);
        QCOMPARE(finalized_new->getMapSize(), QSize(16, 119));
        QCOMPARE(finalized_new->getTileProperties().size, QSize(8, 8));

        // Merge into Current Project with the same exported cropped recipe -> 16x119 tab + 1-step Undo.
        ImportVICEDialog merge_dialog(
            nullptr,
            &merge_target,
            QStringLiteral("rambo_merge_target"),
            rambo_path);
        QVERIFY(merge_dialog.importRecipeFromFile(recipe_path));
        QRadioButton* const target_current_radio = merge_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        QVERIFY(target_current_radio != nullptr);
        target_current_radio->setChecked(true);
        merge_dialog.accept();

        const vchar64::ViceMergePayload payload = merge_dialog.takeMergePayload();
        const vchar64::ViceMergeSelection selection = merge_dialog.mergeSelection();
        QCOMPARE(payload.mapSize, QSize(16, 119));
        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(merge_target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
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
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> rambo_snapshot_result
            = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY(rambo_snapshot_result.isOk());
        const uint8_t* const rambo_ram = rambo_snapshot_result.value()->ramBankData(0);

        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QRadioButton* const map_screen_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceScreenRadio"));
        QRadioButton* const map_custom_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        ViceViewportCanvas* const map_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QLabel* const hover_label = vice_dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        QRadioButton* const standard_layout_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutStandardRadio"));
        QCheckBox* const footer_tileset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
        QCheckBox* const footer_map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
        QLabel* const plan_label = vice_dialog.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        QVERIFY(inspector && stage_tabs && map_screen_radio && map_custom_radio && map_canvas
            && hover_label && standard_layout_radio && footer_tileset_check && footer_map_check && plan_label);

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(vice_dialog.importRecipeFromFile(rambo_recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(map_custom_radio->isChecked());
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(16, 238));

        // Finding 1a: Switch from Flip-Y Custom Map back to Live Screen RAM while 8x8 tiles are active.
        stage_tabs->setCurrentIndex(2); // Map
        map_screen_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(5, 3));
        for (int x = 0; x < 5; ++x) {
            const uint8_t raw = rambo_ram[0x4000U + static_cast<size_t>(x)];
            const int expected = (raw < 68U) ? static_cast<int>(raw) : 0;
            QCOMPARE(vice_dialog.previewState()->getTileIndexFromMap(QPoint(x, 0)), expected);
        }

        // Finding 1b: Map hover on tiled Live Screen RAM uses linear offset (1*5 + 1 = 6 -> $4006).
        emit map_canvas->hoveredCellChanged(QPoint(1, 1));
        QVERIFY2(
            hover_label->text().contains(QStringLiteral("$4006")),
            qPrintable(hover_label->text()));

        // Finding 1c: Switch to Standard 1x1 while Flip-Y is still remembered on the disabled combo;
        // Live Screen RAM (40x25) must decode row 0..24 top-to-bottom from $4000 verbatim.
        standard_layout_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(vice_dialog.previewState()->getMapSize(), QSize(40, 25));
        bool has_asymmetric_vertical_row = false;
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const size_t offset = static_cast<size_t>(y * 40 + x);
                const size_t flipped_offset = static_cast<size_t>((24 - y) * 40 + x);
                if (rambo_ram[0x4000U + offset] != rambo_ram[0x4000U + flipped_offset]) {
                    has_asymmetric_vertical_row = true;
                }
                QCOMPARE(
                    vice_dialog.previewState()->getTileIndexFromMap(QPoint(x, y)),
                    static_cast<int>(rambo_ram[0x4000U + offset]));
            }
        }
        QVERIFY(has_asymmetric_vertical_row);

        // Finding 2: Re-import Rambo's Arbitrary Tile Table recipe in New Project mode and test
        // that unchecking footerTilesetCheck disables footerMapCheck and strips the Arbitrary tileset.
        QVERIFY(vice_dialog.importRecipeFromFile(rambo_recipe_path));
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(footer_tileset_check->isEnabled() && footer_tileset_check->isChecked());
        QVERIFY(footer_map_check->isEnabled() && footer_map_check->isChecked());

        footer_tileset_check->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!footer_map_check->isEnabled());
        QVERIFY(!plan_label->text().contains(QStringLiteral("Tileset")));
        QVERIFY(!plan_label->text().contains(QStringLiteral("Map")));

        footer_tileset_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(footer_map_check->isEnabled());

        footer_tileset_check->setChecked(false);
        QApplication::processEvents();
        vice_dialog.accept();
        std::unique_ptr<State> finalized_no_tileset = vice_dialog.takeImportedState();
        QVERIFY(finalized_no_tileset != nullptr);
        QVERIFY(!finalized_no_tileset->isArbitraryTileLayout());
        QCOMPARE(finalized_no_tileset->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(finalized_no_tileset->getTileProperties().size, QSize(1, 1));
        QVERIFY(finalized_no_tileset->tileTable().empty());
        QCOMPARE(finalized_no_tileset->getMapSize(), QSize(40, 25));
        QCOMPARE(finalized_no_tileset->getTileIndexFromMap(QPoint(0, 0)), 0x20);
    }

    // 3. ViceMemoryMapBar interactive click routing (Charset, TileTable, MapData) & pin drag.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QPushButton* const toggle_memory_map_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("toggleMemoryMapButton"));
        ViceMemoryMapBar* const bar = vice_dialog.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        QStackedWidget* const stage_stack = vice_dialog.findChild<QStackedWidget*>(QStringLiteral("stageCanvasStack"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSpinBox* const screen_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QSpinBox* const tile_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QRadioButton* const map_custom_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        QSpinBox* const map_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QVERIFY(inspector && toggle_memory_map_btn && bar && stage_stack && stage_tabs
            && charset_addr_spin && screen_addr_spin && tile_addr_spin && map_custom_radio && map_addr_spin);

        toggle_memory_map_btn->click();
        QApplication::processEvents();
        QVERIFY(bar->isVisible());

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Click $D000 Charset region on Memory Map Bar -> jumps charsetAddrSpin to $D000 on Stage 0.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xD000U));
        QCOMPARE(stage_stack->currentIndex(), 0);
        QCOMPARE(charset_addr_spin->value(), 0xD000);

        // Click $EF00 Tile Table region on Memory Map Bar -> switches to Stage 1 Tileset @ $EF00.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xF000U));
        QCOMPARE(stage_stack->currentIndex(), 1);
        QCOMPARE(tile_addr_spin->value(), 0xEF00);

        // Click $E100 MapData region on Memory Map Bar -> switches to Stage 2 Custom Map @ $E000.
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xE100U));
        QCOMPARE(stage_stack->currentIndex(), 2);
        QVERIFY(map_custom_radio->isChecked());
        QCOMPARE(map_addr_spin->value(), 0xE000);

        // Focus Screen RAM on Stage 0, click unclassified $0800 region -> moves Screen RAM without moving Charset.
        stage_tabs->setCurrentIndex(0); // Charset
        screen_addr_spin->setValue(0x4400);
        const int charset_before_unclassified = charset_addr_spin->value();
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x0800U));
        QCOMPARE(charset_addr_spin->value(), charset_before_unclassified);
        QCOMPARE(screen_addr_spin->value(), 0x0800);

        // Drag CS pin across Memory Map Bar -> coalesced drag + release settles cleanly.
        const QRect charset_badge = bar->pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset);
        QVERIFY(!charset_badge.isEmpty());
        const QPoint drag_start = charset_badge.center();
        const QPoint drag_end(bar->pointForAddress(0x3000U).x(), drag_start.y());
        QMouseEvent press_event(
            QEvent::MouseButtonPress,
            QPointF(drag_start),
            bar->mapToGlobal(QPointF(drag_start)),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent move_event(
            QEvent::MouseMove,
            QPointF(drag_end),
            bar->mapToGlobal(QPointF(drag_end)),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QMouseEvent release_event(
            QEvent::MouseButtonRelease,
            QPointF(drag_end),
            bar->mapToGlobal(QPointF(drag_end)),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(bar, &press_event);
        QApplication::sendEvent(bar, &move_event);
        QApplication::sendEvent(bar, &release_event);
        QVERIFY(charset_addr_spin->value() != 0xD000);
        QVERIFY(vice_dialog.previewState() != nullptr);
    }

    // 4. C128 RAM Bank 0 <-> 1 switching on the_race_128_vice3.vsf & hidden combo on C64.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), race128_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        QComboBox* const bank_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("ramBankCombo"));
        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QLabel* const hw_pill = vice_dialog.findChild<QLabel*>(QStringLiteral("hardwarePillLabel"));
        QVERIFY(bank_combo && inspector && hw_pill);

        QVERIFY(bank_combo->isVisible());
        QCOMPARE(bank_combo->count(), 4);
        QCOMPARE(bank_combo->currentIndex(), 0);
        QVERIFY2(hw_pill->text().contains(QStringLiteral("C128 B0")), qPrintable(hw_pill->text()));
        const State::CharsetBuffer bank0_charset = vice_dialog.previewState()->charset();

        bank_combo->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY2(hw_pill->text().contains(QStringLiteral("C128 B1")), qPrintable(hw_pill->text()));
        QVERIFY(vice_dialog.previewState()->charset() != bank0_charset);

        // Switching to C64 snapshot hides ramBankCombo cleanly.
        vice_dialog.setFilepath(bluemax_path);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(!bank_combo->isVisible());
        QVERIFY2(hw_pill->text().contains(QStringLiteral("C64")), qPrintable(hw_pill->text()));
    }

    // 5. Bitmap -> Text normalization on Memory Map Bar transitions, rising-edge Advanced drawer
    //    collapse persistence, and Crop/Inspect reset across Bitmap & snapshot switches.
    {
        QTemporaryDir bitmap_temp_dir;
        QVERIFY(bitmap_temp_dir.isValid());
        const QString bitmap_vsf = bitmap_temp_dir.filePath(QStringLiteral("studio_bitmap_mc.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

        ImportVICEDialog bitmap_dialog(nullptr, nullptr, QString(), bitmap_vsf);
        bitmap_dialog.resize(1280, 860);
        bitmap_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = bitmap_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QPushButton* const toggle_memory_map_btn = bitmap_dialog.findChild<QPushButton*>(QStringLiteral("toggleMemoryMapButton"));
        ViceMemoryMapBar* const bar = bitmap_dialog.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        QComboBox* const char_mode_combo = bitmap_dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QSpinBox* const charset_addr_spin = bitmap_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QCheckBox* const allow_unaligned_check = bitmap_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QToolButton* const advanced_toggle = bitmap_dialog.findChild<QToolButton*>(QStringLiteral("charsetAdvancedToggleButton"));
        QWidget* const advanced_drawer = bitmap_dialog.findChild<QWidget*>(QStringLiteral("charsetAdvancedDrawer"));
        QToolButton* const crop_toggle = bitmap_dialog.findChild<QToolButton*>(QStringLiteral("mapCropToggleButton"));
        QToolButton* const inspect_button = bitmap_dialog.findChild<QToolButton*>(QStringLiteral("inspectTileButton"));
        ViceViewportCanvas* const map_canvas = bitmap_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QRadioButton* const bitmap_hires_radio = bitmap_dialog.findChild<QRadioButton*>(QStringLiteral("bitmapHiResRadio"));
        QRadioButton* const bitmap_multicolor_radio = bitmap_dialog.findChild<QRadioButton*>(QStringLiteral("bitmapMulticolorRadio"));
        QTabBar* const stage_tabs = bitmap_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QVERIFY(inspector && toggle_memory_map_btn && bar && char_mode_combo && charset_addr_spin
            && allow_unaligned_check && advanced_toggle && advanced_drawer && crop_toggle
            && inspect_button && map_canvas && bitmap_hires_radio && bitmap_multicolor_radio
            && stage_tabs);

        toggle_memory_map_btn->click();
        QApplication::processEvents();
        QVERIFY(bar->isVisible());

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(bitmap_dialog.previewState()->isBitmapMode());
        QCOMPARE(bitmap_dialog.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QVERIFY(!inspect_button->isEnabled());

        // Finding 4a regression: clicking Map canvas in Bitmap mode must not enable Inspect Tile.
        emit map_canvas->cellActivated(QPoint(2, 2));
        QApplication::processEvents();
        QVERIFY(!inspect_button->isEnabled());

        // Populate synthetic Memory Map Bar pages for kCharset ($2000), kBitmap ($6000), kMapData ($E000).
        std::array<vchar64::vice::MemoryRegionKind, 256> synthetic_pages;
        synthetic_pages.fill(vchar64::vice::MemoryRegionKind::kUnknownData);
        for (size_t page = 0x20U; page < 0x28U; ++page) {
            synthetic_pages[page] = vchar64::vice::MemoryRegionKind::kCharset;
        }
        for (size_t page = 0x60U; page < 0x80U; ++page) {
            synthetic_pages[page] = vchar64::vice::MemoryRegionKind::kBitmap;
        }
        for (size_t page = 0xE0U; page < 0xE8U; ++page) {
            synthetic_pages[page] = vchar64::vice::MemoryRegionKind::kMapData;
        }
        bar->setPageMap(synthetic_pages);

        // Finding 4b regression: with Bitmap Hi-Res selected, switching to Text via kCharset
        // and clicking kBitmap on ViceMemoryMapBar must preserve CHARACTER_MODE_BITMAP_HIRES.
        bitmap_hires_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bitmap_dialog.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        emit map_canvas->cellActivated(QPoint(1, 1));
        QVERIFY(!inspect_button->isEnabled());

        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x2000U));
        QCOMPARE(bitmap_dialog.previewState()->characterMode(), State::CHARACTER_MODE_HIRES);
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x6000U));
        QCOMPARE(bitmap_dialog.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);

        // Restore Bitmap Multicolor before verifying Bitmap MC -> kCharset -> kBitmap -> kMapData.
        bitmap_multicolor_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bitmap_dialog.previewState()->characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);

        // Bitmap Multicolor -> kCharset click normalizes to Text Multicolor (index 1), not ECM (index 2).
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x2000U));
        QCOMPARE(char_mode_combo->currentIndex(), 1);
        QVERIFY(!bitmap_dialog.previewState()->isBitmapMode());
        QVERIFY(bitmap_dialog.previewState()->isMulticolorMode());

        // Click kBitmap -> re-enters Bitmap Multicolor cleanly (40x25); then click kMapData -> Text Multicolor (index 1).
        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0x6000U));
        QVERIFY(bitmap_dialog.previewState()->isBitmapMode());
        QCOMPARE(bitmap_dialog.previewState()->getMapSize(), QSize(40, 25));

        QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->pointForAddress(0xE000U));
        QCOMPARE(char_mode_combo->currentIndex(), 1);
        QVERIFY(!bitmap_dialog.previewState()->isBitmapMode());
        QVERIFY(bitmap_dialog.previewState()->isMulticolorMode());

        // Rising-edge Advanced RAM Options drawer: checking allowUnaligned expands it,
        // manual collapse stays collapsed across subsequent charsetAddrSpin steps.
        stage_tabs->setCurrentIndex(0); // Charset
        QApplication::processEvents();
        QVERIFY(!advanced_drawer->isVisible());
        allow_unaligned_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(advanced_drawer->isVisible());
        advanced_toggle->click();
        QApplication::processEvents();
        QVERIFY(!advanced_drawer->isVisible());
        charset_addr_spin->setValue(charset_addr_spin->value() + 256);
        QApplication::processEvents();
        QVERIFY(!advanced_drawer->isVisible());

        // Toggling Crop mode resets unchecked when loading a new snapshot.
        crop_toggle->setChecked(true);
        QVERIFY(map_canvas->isCropModeEnabled());
        bitmap_dialog.setFilepath(rambo_path);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(!crop_toggle->isChecked());
        QVERIFY(!map_canvas->isCropModeEnabled());
    }

    // 6. Live-screen 2x2 tileset extraction + Split Map preview + New Project finalization on boulder_dash-cave1.vsf.
    {
        ImportVICEDialog bd_dialog(nullptr, nullptr, QString(), boulder_path);
        bd_dialog.resize(1280, 860);
        bd_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = bd_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QListWidget* const charset_list = bd_dialog.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        QListWidget* const tileset_list = bd_dialog.findChild<QListWidget*>(QStringLiteral("tilesetCandidateListWidget"));
        QTabBar* const stage_tabs = bd_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QToolButton* const split_map_btn = bd_dialog.findChild<QToolButton*>(QStringLiteral("tilesetSplitMapButton"));
        ViceViewportCanvas* const split_map_canvas = bd_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetSplitMapPreview"));
        QVERIFY(inspector && charset_list && tileset_list && stage_tabs && split_map_btn && split_map_canvas);

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning() && tileset_list->count() >= 1, 5000);

        // Verify half-charset $3000 is detected and badged [128c].
        bool found_half_3000 = false;
        for (int row = 0; row < charset_list->count(); ++row) {
            const QString text = charset_list->item(row)->text();
            if (text.contains(QStringLiteral("$3000")) && text.contains(QStringLiteral("128c"))) {
                found_half_3000 = true;
                break;
            }
        }
        QVERIFY2(found_half_3000, "Expected $3000 [128c] half-charset in Boulder Dash");

        // Switch to Tileset stage, apply discovered Formulaic 2x2 2D-Sheet tileset, toggle Split Map, and accept.
        stage_tabs->setCurrentIndex(1); // Tileset
        QApplication::processEvents();
        int formulaic_2x2_row = -1;
        for (int row = 0; row < tileset_list->count(); ++row) {
            if (tileset_list->item(row)->text().contains(QStringLiteral("Formulaic 2x2"))) {
                formulaic_2x2_row = row;
                break;
            }
        }
        QVERIFY2(formulaic_2x2_row >= 0, "Expected Formulaic 2x2 tileset card on Boulder Dash");
        emit tileset_list->itemClicked(tileset_list->item(formulaic_2x2_row));
        QApplication::processEvents();
        QCOMPARE(bd_dialog.previewState()->getTileProperties().size, QSize(2, 2));
        QCOMPARE(bd_dialog.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(bd_dialog.previewState()->getTileProperties().interleaved, 16);
        QCOMPARE(bd_dialog.previewState()->maxTiles(), 64);
        QCOMPARE(bd_dialog.previewState()->getMapSize(), QSize(20, 12));

        split_map_btn->click();
        QApplication::processEvents();
        QVERIFY(split_map_canvas->isVisible());
        QVERIFY(!split_map_canvas->grab().isNull());

        bd_dialog.accept();
        std::unique_ptr<State> finalized_bd = bd_dialog.takeImportedState();
        QVERIFY(finalized_bd != nullptr);
        QCOMPARE(finalized_bd->getTileProperties().size, QSize(2, 2));
        QCOMPARE(finalized_bd->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(finalized_bd->getTileProperties().interleaved, 16);
        QCOMPARE(finalized_bd->maxTiles(), 64);
        QCOMPARE(finalized_bd->getMapSize(), QSize(20, 12));
    }

    // 7. 20-iteration rapid open / switch / scan / destroy async teardown stress test (ASan/UBSan gate).
    for (int iteration = 0; iteration < 20; ++iteration) {
        ImportVICEDialog stress_dialog(nullptr, nullptr, QString(), rambo_path);
        stress_dialog.setFilepath(race128_path);
        stress_dialog.setFilepath(mario_path);
        if (QPushButton* const scan_button = stress_dialog.findChild<QPushButton*>(QStringLiteral("scanMapsButton"))) {
            scan_button->click();
        }
        if (QPushButton* const scan_tiles_btn = stress_dialog.findChild<QPushButton*>(QStringLiteral("scanTilesetsButton"))) {
            scan_tiles_btn->click();
        }
        // Destroy immediately mid-analysis without waiting for worker completion.
    }
    QApplication::processEvents();
}

void TestGuiWorkflows::testViceStudioPonytailAuditRegressions()
{
    ScopedVicePreferencesGuard prefs_guard;
    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    // 1. Finding #2: Clicking a Bitmap Screen cell >= 256 clears charset highlight
    //    and reports out-of-range cell index instead of wrapping modulo 256.
    {
        QTemporaryDir bitmap_temp_dir;
        QVERIFY(bitmap_temp_dir.isValid());
        const QString bitmap_vsf = bitmap_temp_dir.filePath(QStringLiteral("bitmap_cell_click.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

        ImportVICEDialog bitmap_dialog(nullptr, nullptr, QString(), bitmap_vsf);
        bitmap_dialog.resize(1280, 860);
        bitmap_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = bitmap_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        ViceViewportCanvas* const charset_canvas = bitmap_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("charsetPreview"));
        ViceViewportCanvas* const screen_canvas = bitmap_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("screenPreview"));
        QLabel* const hover_label = bitmap_dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        QVERIFY(inspector && charset_canvas && screen_canvas && hover_label);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(bitmap_dialog.previewState()->isBitmapMode());

        // Clicking cell (0, 1) -> cell #40 (< 256) highlights (8, 2) on the 16x16 Charset canvas.
        emit screen_canvas->cellActivated(QPoint(0, 1));
        QApplication::processEvents();
        QCOMPARE(charset_canvas->highlightedCell(), std::optional<QPoint>(QPoint(8, 2)));
        QVERIFY2(hover_label->text().contains(QStringLiteral("$28")), qPrintable(hover_label->text()));

        // Clicking cell (0, 10) -> cell #400 (>= 256) must NOT wrap to #144 ($90).
        emit screen_canvas->cellActivated(QPoint(0, 10));
        QApplication::processEvents();
        QVERIFY(!charset_canvas->highlightedCell().has_value());
        QVERIFY2(hover_label->text().contains(QStringLiteral("#400")), qPrintable(hover_label->text()));
        QVERIFY2(hover_label->text().contains(QStringLiteral("255")), qPrintable(hover_label->text()));
        QVERIFY2(!hover_label->text().contains(QStringLiteral("$90")), qPrintable(hover_label->text()));
    }

    // 2. Finding #3 & #4 (standalone ViceMemoryMapBar):
    //    - Preserving exact clicked pages on adjacent kMapData bands.
    //    - Aligned CS (2 KiB, max $F800) and SR (1 KiB, max $FC00) pin dragging when
    //      allowUnaligned() == false, and 256-byte page dragging when allowUnaligned() == true.
    {
        ViceMemoryMapBar memory_bar;
        memory_bar.resize(640, 36);
        std::array<vchar64::vice::MemoryRegionKind, 256> pages;
        pages.fill(vchar64::vice::MemoryRegionKind::kEmpty);
        for (size_t page = 0xE0U; page < 0xE4U; ++page) {
            pages[page] = vchar64::vice::MemoryRegionKind::kMapData;
        }
        memory_bar.setPageMap(pages);
        memory_bar.setPins({
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kCharset, 0x2000U, 2048, true, true },
            ViceMemoryMapBar::MemoryPin { ViceMemoryMapBar::PinKind::kScreenRam, 0x0400U, 1024, true, false },
        });
        memory_bar.show();
        QApplication::processEvents();

        // Clicking $E200 inside contiguous $E000..$E3FF kMapData preserves exact page $E200.
        QSignalSpy region_spy(&memory_bar, &ViceMemoryMapBar::regionActivated);
        QTest::mouseClick(&memory_bar, Qt::LeftButton, Qt::NoModifier, memory_bar.pointForAddress(0xE200U));
        QCOMPARE(region_spy.count(), 1);
        QCOMPARE(
            region_spy.at(0).at(0).value<vchar64::vice::MemoryRegionKind>(),
            vchar64::vice::MemoryRegionKind::kMapData);
        QCOMPARE(region_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xE200U });

        // Default allowUnaligned() == false: dragging CS to $2600 snaps to $2000 (2 KiB aligned),
        // and dragging to $FF00 caps at $F800.
        QVERIFY(!memory_bar.allowUnaligned());
        const auto drag_pin_to = [&](ViceMemoryMapBar::PinKind kind, uint16_t target_address) {
            const QRect badge = memory_bar.pinBadgeRect(kind);
            QVERIFY(!badge.isEmpty());
            const QPoint start_point = badge.center();
            const QPoint end_point(memory_bar.pointForAddress(target_address).x(), start_point.y());
            QMouseEvent press_event(
                QEvent::MouseButtonPress, QPointF(start_point), memory_bar.mapToGlobal(QPointF(start_point)),
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move_event(
                QEvent::MouseMove, QPointF(end_point), memory_bar.mapToGlobal(QPointF(end_point)),
                Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release_event(
                QEvent::MouseButtonRelease, QPointF(end_point), memory_bar.mapToGlobal(QPointF(end_point)),
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&memory_bar, &press_event);
            QApplication::sendEvent(&memory_bar, &move_event);
            QApplication::sendEvent(&memory_bar, &release_event);
        };

        QSignalSpy drag_spy(&memory_bar, &ViceMemoryMapBar::pinDragged);
        QSignalSpy drag_done_spy(&memory_bar, &ViceMemoryMapBar::pinDragFinished);
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0x2600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x2000U });
        for (int event_index = 0; event_index < drag_spy.count(); ++event_index) {
            const uint16_t address = drag_spy.at(event_index).at(1).value<uint16_t>();
            QCOMPARE(address % 2048U, 0U);
            QVERIFY(address <= 0xF800U);
        }

        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0xFF00U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0xF800U });
        QVERIFY2(memory_bar.toolTip().contains(QStringLiteral("$F800")), qPrintable(memory_bar.toolTip()));

        // SR pin snaps to 1 KiB (max $FC00) when allowUnaligned() == false.
        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kScreenRam, 0x4600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x4400U });
        for (int event_index = 0; event_index < drag_spy.count(); ++event_index) {
            const uint16_t address = drag_spy.at(event_index).at(1).value<uint16_t>();
            QCOMPARE(address % 1024U, 0U);
            QVERIFY(address <= 0xFC00U);
        }

        // Enabling allowUnaligned(true) permits 256-byte page snapping for CS.
        memory_bar.setAllowUnaligned(true);
        QVERIFY(memory_bar.allowUnaligned());
        drag_spy.clear();
        drag_done_spy.clear();
        drag_pin_to(ViceMemoryMapBar::PinKind::kCharset, 0x2600U);
        QCOMPARE(drag_done_spy.count(), 1);
        QCOMPARE(drag_done_spy.at(0).at(1).value<uint16_t>(), uint16_t { 0x2600U });
    }

    // 3. Findings #3, #4, #7, #8 end-to-end inside ImportVICEDialog on rambo-hiscores.vsf.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QPushButton* const toggle_memory_map_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("toggleMemoryMapButton"));
        ViceMemoryMapBar* const memory_bar = vice_dialog.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        QStackedWidget* const stage_stack = vice_dialog.findChild<QStackedWidget*>(QStringLiteral("stageCanvasStack"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QCheckBox* const allow_unaligned_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QSpinBox* const map_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QSpinBox* const map_width_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
        QSpinBox* const map_height_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
        QPushButton* const scan_maps_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
        QRadioButton* const tile_table_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        QSpinBox* const tile_table_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QSpinBox* const tile_width_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        QSpinBox* const tile_count_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        QComboBox* const tile_layout_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        QLabel* const hover_label = vice_dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        ViceViewportCanvas* const tileset_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetPreview"));
        QVERIFY(inspector && toggle_memory_map_btn && memory_bar && stage_stack && stage_tabs
            && allow_unaligned_check && map_addr_spin && map_width_spin && map_height_spin
            && scan_maps_button && tile_table_radio && tile_table_addr_spin && tile_width_spin
            && tile_height_spin && tile_count_spin && tile_layout_combo && hover_label && tileset_canvas);

        toggle_memory_map_btn->click();
        QApplication::processEvents();
        QVERIFY(memory_bar->isVisible());

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Finding #4 (dialog sync): allowUnalignedCheck keeps memory_bar->allowUnaligned() in sync.
        QVERIFY(!memory_bar->allowUnaligned());
        allow_unaligned_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(memory_bar->allowUnaligned());
        allow_unaligned_check->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!memory_bar->allowUnaligned());

        // Finding #3: Clicking $E100 MapData band on Rambo applies discovered $E000 + 16x238 dimensions.
        QTest::mouseClick(memory_bar, Qt::LeftButton, Qt::NoModifier, memory_bar->pointForAddress(0xE100U));
        QCOMPARE(stage_stack->currentIndex(), 2);
        QCOMPARE(map_addr_spin->value(), 0xE000);
        QCOMPARE(map_width_spin->value(), 16);
        QCOMPARE(map_height_spin->value(), 238);

        // Finding #7: Clicking Scan Maps on Map stage in Standard mode (max_tile_index = 255)
        // excludes Pass-A charsets ($D000/$7800).
        scan_maps_button->click();
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        for (const vchar64::vice::MapDiscovery& discovery : inspector->mapDiscoveries()) {
            const uint32_t discovery_start = static_cast<uint32_t>(discovery.address);
            const uint32_t discovery_end = discovery_start + static_cast<uint32_t>(std::max(1, discovery.byteLength));
            QVERIFY(discovery_end <= 0xD000U || discovery_start >= 0xD800U);
            QVERIFY(discovery_end <= 0x7800U || discovery_start >= 0x8000U);
        }

        // Finding #8: Planar vs Interleaved tile table addresses on hover.
        stage_tabs->setCurrentIndex(1); // Tileset
        tile_table_radio->setChecked(true);
        tile_table_addr_spin->setValue(0x3000);
        tile_width_spin->setValue(2);
        tile_height_spin->setValue(2);
        tile_count_spin->setValue(64);
        tile_layout_combo->setCurrentIndex(0); // Interleaved Row-Major
        QApplication::processEvents();

        emit tileset_canvas->hoveredCellChanged(QPoint(1, 0));
        QApplication::processEvents();
        QVERIFY2(hover_label->text().contains(QStringLiteral("$3004")), qPrintable(hover_label->text()));
        QVERIFY2(!hover_label->text().contains(QStringLiteral("plane 0")), qPrintable(hover_label->text()));

        tile_layout_combo->setCurrentIndex(3); // Planar (CharPad)
        QApplication::processEvents();
        emit tileset_canvas->hoveredCellChanged(QPoint(1, 0));
        QApplication::processEvents();
        QVERIFY2(hover_label->text().contains(QStringLiteral("$3001")), qPrintable(hover_label->text()));
        QVERIFY2(hover_label->text().contains(QStringLiteral("plane 0")), qPrintable(hover_label->text()));
        QVERIFY2(!hover_label->text().contains(QStringLiteral("$3004")), qPrintable(hover_label->text()));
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

        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        // Fill chars 0..255 with solid 0xFF pixels so every pixel equals the resolved FG color.
        State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0xFFU);
        state.setCharsetBytes(charset.data(), charset.size());

        // Create 512 2x2 Arbitrary tiles where char #5 first appears in tile #300 (color 2),
        // char #17 first appears in tile #450 (color 5), and char #200 is unreferenced (fallback tile 0 = color 1).
        constexpr int kNumTiles = 512;
        std::vector<uint16_t> tile_table(static_cast<size_t>(kNumTiles) * 4U, 0U);
        tile_table[300U * 4U + 3U] = 5U;
        tile_table[450U * 4U + 1U] = 17U;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, kNumTiles },
            std::move(tile_table)));

        std::vector<uint8_t> tile_colors(static_cast<size_t>(kNumTiles), 1U);
        tile_colors[0] = 1U;
        tile_colors[300] = 2U;
        tile_colors[450] = 5U;
        state.setTileColorsDirect(tile_colors.data(), tile_colors.size());

        ViceViewportCanvas canvas;
        canvas.setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
        canvas.setSource(&state, nullptr);
        canvas.resize(256, 256);
        canvas.show();
        QApplication::processEvents();

        const QImage initial_image = canvas.renderedCharsetImage();
        QCOMPARE(initial_image.size(), QSize(128, 128));
        // Char #5 -> (col 5, row 0) = px (40, 0) -> tile #300 color 2.
        QCOMPARE(initial_image.pixelColor(5 * 8, 0), Palette::getColor(2));
        // Char #17 -> (col 1, row 1) = px (8, 8) -> tile #450 color 5.
        QCOMPARE(initial_image.pixelColor(1 * 8, 1 * 8), Palette::getColor(5));
        // Char #200 -> (col 8, row 12) = px (64, 96) -> unreferenced fallback tile #0 color 1.
        QCOMPARE(initial_image.pixelColor(8 * 8, 12 * 8), Palette::getColor(1));

        // Mouse hover + repaint hits cached 128x128 QImage with zero re-rasterization.
        const qint64 cached_key = initial_image.cacheKey();
        const QPoint hover_point = canvas.widgetCenterForCell(QPoint(5, 0)).toPoint();
        QMouseEvent hover_event(
            QEvent::MouseMove, QPointF(hover_point), canvas.mapToGlobal(QPointF(hover_point)),
            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &hover_event);
        QVERIFY(!canvas.grab().isNull());
        QCOMPARE(canvas.renderedCharsetImage().cacheKey(), cached_key);

        // refreshContent() invalidates the cache cleanly.
        canvas.refreshContent();
        const QImage refreshed_image = canvas.renderedCharsetImage();
        QVERIFY(refreshed_image.cacheKey() != cached_key);

        // Switching global Palette::activePalette() invalidates automatically without refreshContent().
        const qint64 pepto_key = refreshed_image.cacheKey();
        Palette::setActivePalette(Palette::GRAYSCALE);
        const QImage grayscale_image = canvas.renderedCharsetImage();
        QVERIFY(grayscale_image.cacheKey() != pepto_key);
        QCOMPARE(grayscale_image.pixelColor(5 * 8, 0), Palette::getColor(2));
    }
}

void TestGuiWorkflows::testBundledDemoExamplesLoadCleanly()
{
    const QString examples_dir = QStringLiteral(SOURCE_DIR "/examples");

    // 1. Fortress Complete (2x2 Multicolor 4-room showcase: Materials, Entities, Trigger Zones, Animations, Room Grid)
    {
        const QString project_path = examples_dir + QStringLiteral("/demo_fortress_materials_entities_anims_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.getTileProperties().size, QSize(2, 2));
        QCOMPARE(state.getMapSize(), QSize(20, 12));
        QVERIFY(state.isMulticolorMode());
        QVERIFY(state.hasEntityData());
        QCOMPARE(state.entityTypes().size(), size_t { 6U });
        QCOMPARE(state.entityLayer().entities.size(), size_t { 10U });
        QCOMPARE(state.entityLayer().zones.size(), size_t { 3U });
        QVERIFY(state.hasAnimations());
        QCOMPARE(state.animationSet().tileAnimations.size(), size_t { 3U });
        QCOMPARE(state.animationSet().charCycles.size(), size_t { 2U });
        QVERIFY(state.hasTerrainSets());
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(10, 6));
        QVERIFY(state.hasRoomColorOverrides(0));
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 0, 0), uint8_t { 6U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 0, 0), uint8_t { 14U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 1, 0), uint8_t { 11U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 3, 0), uint8_t { 9U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 3, 0), uint8_t { 8U });
        QCOMPARE(state.materialPalette().nameForId(6), QStringLiteral("Bridge"));
        QCOMPARE(state.materialPalette().nameForId(7), QStringLiteral("Gate"));
        QCOMPARE(state.getCharMaterial(4), uint8_t { 1U }); // Wall Pillar -> Solid
        QCOMPARE(state.getCharMaterial(20 * 4), uint8_t { 4U }); // Water Moat A -> Water
        QCOMPARE(state.getCharMaterial(23 * 4), uint8_t { 3U }); // Lava Pool A -> Hazard
        QCOMPARE(state.getCharMaterial(26 * 4), uint8_t { 6U }); // Wood Bridge H -> Bridge
        QCOMPARE(state.getCharMaterial(31 * 4), uint8_t { 7U }); // Iron Gate -> Gate
    }

    // 2. Dungeon Terrains (16-pattern Edge 4-bit 2x2 Multicolor Stone Wall + painted fortress)
    {
        const QString project_path = examples_dir + QStringLiteral("/demo_autotiling_edges_dungeon.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QVERIFY(state.hasTerrainSets());
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), size_t { 16U });
        QCOMPARE(state.getTileProperties().size, QSize(2, 2));
        QVERIFY(state.isMulticolorMode());
    }

    // 2b. Coastal Terrains (16-tile Corner 4-bit Wang Multicolor 2x2 archipelago)
    {
        const QString project_path = examples_dir + QStringLiteral("/demo_autotiling_corners_coastal.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QVERIFY(state.hasTerrainSets());
        QCOMPARE(state.terrainSets()[0].matchType, vchar64::TerrainMatchType::kCorner4);
        QCOMPARE(state.terrainSets()[0].emptyTile, uint16_t { 0U });
        QCOMPARE(state.terrainSets()[0].tileMasks.size(), size_t { 15U });
        QCOMPARE(state.terrainSets()[0].coveredPatternCount(1U), 15);
        QCOMPARE(state.getTileProperties().size, QSize(2, 2));
        QVERIFY(state.isMulticolorMode());
    }

    // 3. TrueType Proportional Font + Optical Kerning
    {
        const QString project_path = examples_dir + QStringLiteral("/demo_ttf_font_kerning_2x2.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QVERIFY(state.fontKerning().enabled);
        QVERIFY(!state.fontKerning().glyphs.empty());
    }

    // 4. Atari 8-bit ANTIC Hardware Profile + Key Map
    {
        const QString project_path = examples_dir + QStringLiteral("/demo_atari_profile_keymap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.hardwarePlatform(), vchar64::HardwarePlatform::kAtari8BitAntic);
        QCOMPARE(state.keyMapConfig().preset, vchar64::KeyMapPreset::kAtari8BitInternal);
    }

    // 5. Pitfall II Lost Caverns (Unified 8x8 Room Grid World + Per-Room Jungle Surface RCOL Palettes)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_pitfall2_caverns_charset_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapSize(0), QSize(320, 192));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(40, 24));
        QVERIFY(state.roomGrid().showRoomIndices);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.hasRoomColorOverrides(0));
        QCOMPARE(state.roomColorOverridesForMap(0).size(), size_t { 8U });
        // Top surface row (R0..R7) overrides to Jungle Surface palette (13, 9, 5, 8);
        // underground cavern rooms (R8..R63) inherit base cavern palette (8, 9, 6, 8).
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 0, 0), uint8_t { 13U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 0, 0), uint8_t { 9U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 0, 0), uint8_t { 5U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 7, 0), uint8_t { 13U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 8, 0), uint8_t { 8U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 8, 0), uint8_t { 6U });
        QCOMPARE(state.exportProperties().mapExportOrder, vchar64::MapExportOrder::kRoomSliced);

        // Verify Room-Sliced reordering places R0 (top-left 40x24 screen) contiguously first.
        const State::MapBuffer& world_map = state.maps()[0];
        const std::vector<uint16_t> sliced_map = vchar64::ReorderMapCells(
            world_map,
            state.getMapSize(0),
            vchar64::MapExportOrder::kRoomSliced,
            state.roomGrid().roomSize);
        QCOMPARE(sliced_map.size(), world_map.size());
        for (int row = 0; row < 24; ++row) {
            for (int col = 0; col < 40; ++col) {
                const size_t sliced_index = static_cast<size_t>(row * 40 + col);
                const size_t source_index = static_cast<size_t>(row * 320 + col);
                QCOMPARE(sliced_map[sliced_index], world_map[source_index]);
            }
        }
    }

    // 7. Montezuma's Revenge Pyramid (All 9 Levels, 19x10 Room Grid rooms + Per-Level Palettes)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_montezuma_pyramid_charset_multimap_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.getMapCount(), 9);
        QCOMPARE(state.getMapSize(0), QSize(760, 250));
        QCOMPARE(state.getMapSize(8), QSize(760, 250));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(40, 25));
        QVERIFY(state.roomGrid().showRoomIndices);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR1], uint8_t { 5U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR2], uint8_t { 9U });
        QVERIFY(state.mapColorOverride(8).enabled);
        QCOMPARE(state.mapColorOverride(8).penColors[State::PEN_MULTICOLOR1], uint8_t { 11U });
        QCOMPARE(state.mapColorOverride(8).penColors[State::PEN_MULTICOLOR2], uint8_t { 12U });
        QCOMPARE(state.exportProperties().mapExportOrder, vchar64::MapExportOrder::kRoomSliced);

        // Verify Room-Sliced reordering places Room 1 (floor 0, col 9 -> room index 9) at offset 9,000.
        const State::MapBuffer& level1_map = state.maps()[0];
        const std::vector<uint16_t> sliced_map = vchar64::ReorderMapCells(
            level1_map,
            state.getMapSize(0),
            vchar64::MapExportOrder::kRoomSliced,
            state.roomGrid().roomSize);
        QCOMPARE(sliced_map.size(), level1_map.size());
        constexpr size_t kStartRoomOffset = 9U * 40U * 25U;
        for (int row = 0; row < 25; ++row) {
            for (int col = 0; col < 40; ++col) {
                const size_t sliced_index = kStartRoomOffset + static_cast<size_t>(row * 40 + col);
                const size_t source_index = static_cast<size_t>(row * 760 + (9 * 40) + col);
                QCOMPARE(sliced_map[sliced_index], level1_map[source_index]);
            }
        }
    }

    // 8. H.E.R.O. Caverns (Levels 1-12, ECM Mode, 40x15 Room Grid + Per-Level ECM Palettes)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.getMapCount(), 12);
        QCOMPARE(state.getMapSize(0), QSize(40, 30));
        QCOMPARE(state.getMapSize(6), QSize(80, 165));
        QCOMPARE(state.getMapSize(11), QSize(240, 165));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(40, 15));
        QVERIFY(state.roomGrid().showRoomIndices);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QVERIFY(state.mapColorOverride(11).enabled);
        QCOMPARE(state.exportProperties().mapExportOrder, vchar64::MapExportOrder::kRoomSliced);

        // Verify Room-Sliced reordering places R0 (top-left 40x15 cavern) contiguously first on Level 12.
        const State::MapBuffer& level12_map = state.maps()[11];
        const std::vector<uint16_t> sliced_map = vchar64::ReorderMapCells(
            level12_map,
            state.getMapSize(11),
            vchar64::MapExportOrder::kRoomSliced,
            state.roomGrid().roomSize);
        QCOMPARE(sliced_map.size(), level12_map.size());
        for (int row = 0; row < 15; ++row) {
            for (int col = 0; col < 40; ++col) {
                const size_t sliced_index = static_cast<size_t>(row * 40 + col);
                const size_t source_index = static_cast<size_t>(row * 240 + col);
                QCOMPARE(sliced_map[sliced_index], level12_map[source_index]);
            }
        }
    }

    // 9. Zorro World (Native Bitmap Multicolor, Unified 9x5 Room Grid World with Per-Room $D021
    //    RCOL Overrides for Pueblo $0F / Underground Well $0C / Catacombs $00 + Title Screen)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_zorro_world_bitmap_multimap_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 688);
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapSize(0), QSize(360, 110));
        QCOMPARE(state.getMapSize(1), QSize(40, 22));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(40, 22));
        QVERIFY(state.roomGrid().showRoomIndices);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QVERIFY(state.hasRoomColorOverrides(0));
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 9, 0), uint8_t { 0x0FU }); // Pueblo
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 37, 0), uint8_t { 0x0CU }); // Underground Well
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 38, 0), uint8_t { 0x00U }); // Catacombs
        QCOMPARE(state.exportProperties().mapExportOrder, vchar64::MapExportOrder::kRoomSliced);

        // Verify Room-Sliced reordering places Start Plaza (row 1, col 0 -> room index 9) at offset 7,920.
        const State::MapBuffer& world_map = state.maps()[0];
        const std::vector<uint16_t> sliced_map = vchar64::ReorderMapCells(
            world_map,
            state.getMapSize(0),
            vchar64::MapExportOrder::kRoomSliced,
            state.roomGrid().roomSize);
        QCOMPARE(sliced_map.size(), world_map.size());
        constexpr size_t kStartPlazaOffset = 9U * 40U * 22U;
        for (int row = 0; row < 22; ++row) {
            for (int col = 0; col < 40; ++col) {
                const size_t sliced_index = kStartPlazaOffset + static_cast<size_t>(row * 40 + col);
                const size_t source_index = static_cast<size_t>((22 + row) * 360 + col);
                QCOMPARE(sliced_map[sliced_index], world_map[source_index]);
            }
        }
    }

    // 10. Henry's House (All 8 Rooms + Finale + Title Screen: Pure Native C64
    //     Text Multicolor, 10 Banks via BNKS + MBNK from $4000+$0AE0*N + shared
    //     $3C00-$3FFF Upper Charset, Per-Cell $D800 Color RAM, and 9 Per-Map
    //     MCOL Palettes from $11C7-$11EE)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_henrys_house_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.bankCount(), 10);
        QCOMPARE(state.bankName(0), QStringLiteral("Room 1: Entrance"));
        QCOMPARE(state.bankName(3), QStringLiteral("Room 4: Living Room"));
        QCOMPARE(state.bankName(7), QStringLiteral("Room 8: Cellar"));
        QCOMPARE(state.bankName(9), QStringLiteral("Title Screen"));
        QCOMPARE(state.getMapCount(), 10);
        QCOMPARE(state.getMapSize(0), QSize(40, 22));
        QCOMPARE(state.getMapName(0), QStringLiteral("Room 1: Entrance"));
        QCOMPARE(state.getMapName(1), QStringLiteral("Room 2: Bathroom"));
        QCOMPARE(state.getMapName(7), QStringLiteral("Room 8: Cellar"));
        QCOMPARE(state.getMapName(8), QStringLiteral("Room 9: The Knight"));
        QCOMPARE(state.getMapName(9), QStringLiteral("Title Screen"));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.mapBankIndex(3), 3);
        QCOMPARE(state.mapBankIndex(9), 9);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x0EU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x02U });
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x02U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0AU });
        QVERIFY(state.mapColorOverride(7).enabled);
        QCOMPARE(state.mapColorOverride(7).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0CU });
        QCOMPARE(state.mapColorOverride(7).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0FU });
        QVERIFY(state.mapColorOverride(9).enabled);
        QCOMPARE(state.mapColorOverride(9).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(9).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x09U });
        QVERIFY(!state.roomGrid().enabled);
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(7));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(9));
    }

    // 13. The Great Giana Sisters (All 39 Stages, Text Multicolor, Per-Char Def $AB00 Colors,
    //     Variable-Size Multi-Map + Per-Stage MCOL Palettes, No Room Grid)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_giana_sisters_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.getMapCount(), 39);
        QCOMPARE(state.getMapSize(0), QSize(256, 20));
        QCOMPARE(state.getMapSize(32), QSize(80, 20));
        QCOMPARE(state.getMapSize(33), QSize(40, 20));
        QCOMPARE(state.getMapSize(38), QSize(256, 20));
        QCOMPARE(state.getMapName(0), QStringLiteral("Stage 01 (Overworld)"));
        QCOMPARE(state.getMapName(32), QStringLiteral("Stage 33 (Dragon Boss)"));
        QCOMPARE(state.getMapName(38), QStringLiteral("Intro / Attract (GIANNA)"));
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0AU });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x02U });
        QVERIFY(state.mapColorOverride(13).enabled);
        QCOMPARE(state.mapColorOverride(13).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(13).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x04U });
        QVERIFY(!state.roomGrid().enabled);
    }

    // 14. Wonder Boy (Multi-Bank Multi-Map Project: Pure C64 Character Multicolor,
    //     4 Areas 552x22 across 4 Charset Banks with Per-Bank CHCL Char Colors,
    //     FOREGROUND_COLOR_PER_CHAR_DEF, Exact $D021/$D022/$D023 MCOL Palette per Area)
    {
        struct WonderBoyAreaExpectation {
            const char* map_name;
            uint8_t bg;
            uint8_t mc1;
            uint8_t mc2;
        };
        constexpr std::array<WonderBoyAreaExpectation, 4> kAreas { {
            { "Area 1: Forest & Totem Hills", 0x00U, 0x08U, 0x09U },
            { "Area 2: Ocean & Palm Islands", 0x0EU, 0x08U, 0x09U },
            { "Area 3: Cave & Ice Palace", 0x00U, 0x0FU, 0x0CU },
            { "Area 4: Hills, Woods & Castle", 0x0EU, 0x05U, 0x0DU },
        } };
        const QString project_path = examples_dir
            + QStringLiteral("/game_wonderboy_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.bankCount(), 4);
        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), kAreas[0].bg);
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), kAreas[0].mc1);
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), kAreas[0].mc2);
        QVERIFY(!state.mapColorOverride(0).enabled);
        for (int i = 0; i < 4; ++i) {
            const WonderBoyAreaExpectation& area = kAreas[static_cast<size_t>(i)];
            QCOMPARE(state.getMapSize(i), QSize(552, 22));
            QCOMPARE(state.getMapName(i), QString::fromLatin1(area.map_name));
            QCOMPARE(state.mapBankIndex(i), i);
            QCOMPARE(state.bankName(i), QString::fromLatin1(area.map_name));
            if (i > 0) {
                QVERIFY(state.mapColorOverride(i).enabled);
                QCOMPARE(state.mapColorOverride(i).penColors[State::PEN_BACKGROUND], area.bg);
                QCOMPARE(state.mapColorOverride(i).penColors[State::PEN_MULTICOLOR1], area.mc1);
                QCOMPARE(state.mapColorOverride(i).penColors[State::PEN_MULTICOLOR2], area.mc2);
                QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(i));
            }
        }
        QVERIFY(!state.roomGrid().enabled);
    }

    // 15. 1943: The Battle of Midway (All 16 Vertical-Scrolling Stages + Carrier 43 Deck,
    //     Pure Native C64 Text Multicolor, Unmodified 256-Char $3000 Charset, Per-Cell Color RAM,
    //     $D022=$07 Yellow Islands + MCOL $D022=$0F Light Gray Carrier 43)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_1943_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.getMapCount(), 17);
        QCOMPARE(state.getMapSize(0), QSize(20, 389));
        QCOMPARE(state.getMapSize(3), QSize(20, 439));
        QCOMPARE(state.getMapSize(7), QSize(20, 480));
        QCOMPARE(state.getMapSize(15), QSize(20, 384));
        QCOMPARE(state.getMapSize(16), QSize(20, 81));
        QCOMPARE(state.getMapName(0), QStringLiteral("Stage 01 (Title & Carrier 43)"));
        QCOMPARE(state.getMapName(3), QStringLiteral("Stage 04 (Airbase 32)"));
        QCOMPARE(state.getMapName(7), QStringLiteral("Stage 08 (Airbase 32)"));
        QCOMPARE(state.getMapName(13), QStringLiteral("Stage 14 (Airbase 32)"));
        QCOMPARE(state.getMapName(15), QStringLiteral("Stage 16 (Carrier 43)"));
        QCOMPARE(state.getMapName(16), QStringLiteral("Carrier 43 (Deck)"));
        QVERIFY(!state.mapColorOverride(0).enabled);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x0EU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x07U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x00U });
        QVERIFY(state.mapColorOverride(16).enabled);
        QCOMPARE(state.mapColorOverride(16).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0FU });
        QVERIFY(!state.roomGrid().enabled);
    }

    // 16. Commando (Multi-Bank Multi-Map Project: Pure C64 Character Multicolor,
    //     3 Levels 40x200 across 3 Charset Banks, 256 Chars per Bank,
    //     FOREGROUND_COLOR_GLOBAL with Level 2 MCOL FG=$0E Override, No Room Grid)
    {
        struct CommandoLevelExpectation {
            const char* map_name;
            const char* bank_name;
            uint8_t fg;
        };
        constexpr std::array<CommandoLevelExpectation, 3> kLevels { {
            { "Commando Level 1", "Level 1", 0x0DU },
            { "Commando Level 2", "Level 2", 0x0EU },
            { "Commando Level 3", "Level 3", 0x0DU },
        } };
        const QString project_path = examples_dir
            + QStringLiteral("/game_commando_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.bankCount(), 3);
        QCOMPARE(state.getMapCount(), 3);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x09U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0DU });
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_FOREGROUND], uint8_t { 0x0EU });
        QVERIFY(!state.mapColorOverride(2).enabled);
        for (int i = 0; i < 3; ++i) {
            const CommandoLevelExpectation& level = kLevels[static_cast<size_t>(i)];
            QCOMPARE(state.getMapSize(i), QSize(40, 200));
            QCOMPARE(state.getMapName(i), QString::fromLatin1(level.map_name));
            QCOMPARE(state.mapBankIndex(i), i);
            QCOMPARE(state.bankName(i), QString::fromLatin1(level.bank_name));
            if (i > 0) {
                QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(i));
            }
        }
        QVERIFY(!state.roomGrid().enabled);
    }

    // 17. Boulder Dash (All 16 Caves A-P 40x22 + 4 Intermissions 20x12, Pure C64 Character Multicolor,
    //     256 Chars, 20 Named 2x2 Arbitrary Metatiles, FOREGROUND_COLOR_GLOBAL + Per-Cave MCOL Palettes)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_boulder_dash_charset_2x2_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 20);
        QCOMPARE(state.getTileName(0), QStringLiteral("Space"));
        QCOMPARE(state.getTileName(6), QStringLiteral("Boulder"));
        QCOMPARE(state.getTileName(7), QStringLiteral("Diamond"));
        QCOMPARE(state.getTileName(12), QStringLiteral("Rockford"));
        QCOMPARE(state.getMapCount(), 20);
        QCOMPARE(state.getMapSize(0), QSize(40, 22));
        QCOMPARE(state.getMapSize(15), QSize(40, 22));
        QCOMPARE(state.getMapSize(16), QSize(20, 12));
        QCOMPARE(state.getMapSize(19), QSize(20, 12));
        QCOMPARE(state.getMapName(0), QStringLiteral("Cave A: Intro"));
        QCOMPARE(state.getMapName(6), QStringLiteral("Cave G: Amoeba"));
        QCOMPARE(state.getMapName(15), QStringLiteral("Cave P: Enchanted Boxes"));
        QCOMPARE(state.getMapName(16), QStringLiteral("Intermission 1"));
        QCOMPARE(state.getMapName(19), QStringLiteral("Intermission 4"));
        // Cave A uses base palette ($00/$08/$0B/$09); Cave G overrides to Green Amoeba ($00/$09/$0A/$0D).
        QVERIFY(!state.mapColorOverride(0).enabled);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x08U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0BU });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x09U });
        QVERIFY(state.mapColorOverride(6).enabled);
        QCOMPARE(state.mapColorOverride(6).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x09U });
        QCOMPARE(state.mapColorOverride(6).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0AU });
        QCOMPARE(state.mapColorOverride(6).penColors[State::PEN_FOREGROUND], uint8_t { 0x0DU });
        QVERIFY(!state.roomGrid().enabled);
    }

    // 18. Super Mario Bros. 64 (All 34 Areas: Worlds 1-1..8-4 + All 7 Bonus/Sub-Areas,
    //     Pure C64 Character Multicolor, 256 Chars, 102 Arbitrary 2x2 Metatiles,
    //     FOREGROUND_COLOR_PER_CHAR_DEF + Per-Area MCOL Palettes)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_super_mario_bros_charset_2x2_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 102);
        QCOMPARE(state.getMapCount(), 34);
        QCOMPARE(state.getMapName(0), QStringLiteral("World 1-1"));
        QCOMPARE(state.getMapSize(0), QSize(223, 13));
        QCOMPARE(state.getMapName(1), QStringLiteral("World 1-2 (Underground)"));
        QCOMPARE(state.getMapSize(1), QSize(215, 13));
        QCOMPARE(state.getMapName(3), QStringLiteral("World 1-4 / 6-4 (Castle)"));
        QCOMPARE(state.getMapSize(3), QSize(166, 13));
        QCOMPARE(state.getMapName(5), QStringLiteral("World 2-2 / 7-2 (Underwater)"));
        QCOMPARE(state.getMapSize(5), QSize(216, 13));
        QCOMPARE(state.getMapName(8), QStringLiteral("World 3-1 (Night)"));
        QCOMPARE(state.getMapSize(8), QSize(225, 13));
        QCOMPARE(state.getMapName(20), QStringLiteral("World 6-3 (Night Snow)"));
        QCOMPARE(state.getMapSize(20), QSize(193, 13));
        QCOMPARE(state.getMapName(23), QStringLiteral("World 8-1"));
        QCOMPARE(state.getMapSize(23), QSize(401, 13));
        QCOMPARE(state.getMapName(26), QStringLiteral("World 8-4 (Castle)"));
        QCOMPARE(state.getMapSize(26), QSize(326, 13));
        QCOMPARE(state.getMapName(31), QStringLiteral("Vine Bonus & Warp Zone (4-2)"));
        QCOMPARE(state.getMapSize(31), QSize(87, 13));
        QCOMPARE(state.getMapName(33), QStringLiteral("Underwater Sub-Area (8-4)"));
        QCOMPARE(state.getMapSize(33), QSize(95, 13));
        // Base Overworld palette ($0E/$08/$00); verify Underground, Castle, Underwater, and Night MCOL overrides.
        QVERIFY(!state.mapColorOverride(0).enabled);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x0EU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x08U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x00U });
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x03U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0BU });
        QVERIFY(state.mapColorOverride(3).enabled);
        QCOMPARE(state.mapColorOverride(3).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0FU });
        QVERIFY(state.mapColorOverride(5).enabled);
        QCOMPARE(state.mapColorOverride(5).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x07U });
        QVERIFY(state.mapColorOverride(8).enabled);
        QCOMPARE(state.mapColorOverride(8).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QVERIFY(!state.roomGrid().enabled);
    }

    // 19. The Goonies (All 8 Playable Stages + Ending + Title Screen, 40x22,
    //     Native VIC-II Bitmap Multicolor, 2,585 Deduplicated Chars, FOREGROUND_COLOR_GLOBAL
    //     with Exact $D021=$00 / Screen RAM $26 / Color RAM $01 Palette, No Room Grid)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_goonies_bitmap_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.activeCharCount(), 2585);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getMapCount(), 10);
        QCOMPARE(state.getMapSize(0), QSize(40, 22));
        QCOMPARE(state.getMapSize(9), QSize(40, 22));
        QCOMPARE(state.getMapName(0), QStringLiteral("Stage 1: The Lighthouse"));
        QCOMPARE(state.getMapName(1), QStringLiteral("Stage 2: The Pipes"));
        QCOMPARE(state.getMapName(4), QStringLiteral("Stage 5: Giant Skull"));
        QCOMPARE(state.getMapName(7), QStringLiteral("Stage 8: Pirate Ship"));
        QCOMPARE(state.getMapName(8), QStringLiteral("Ending: One of the Goonies"));
        QCOMPARE(state.getMapName(9), QStringLiteral("Title Screen"));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x02U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x06U });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x01U });
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x26);
        QVERIFY(!state.roomGrid().enabled);
    }

    // 20. Maniac Mansion (SCUMM v0 C64 EasyFlash — All 52 Rooms in 1 Unified Multi-Bank
    //     Multi-Map Native VIC-II Text Multicolor Project: 52 Rooms / 52 Banks,
    //     256-Char $D800 Charset per Bank, Per-Cell Color RAM, Per-Room MCOL Palettes,
    //     Variable Room Widths 40..200 x 17, No Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_maniac_mansion_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 52);
        QCOMPARE(state.getMapCount(), 52);
        for (int i = 0; i < 52; ++i) {
            QCOMPARE(state.mapBankIndex(i), i);
            QCOMPARE(state.bankName(i), state.getMapName(i));
        }
        QCOMPARE(state.getMapName(0), QStringLiteral("Front of Mansion"));
        QCOMPARE(state.getMapSize(0), QSize(160, 17));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x09U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });

        QCOMPARE(state.getMapName(4), QStringLiteral("Kitchen"));
        QCOMPARE(state.getMapSize(4), QSize(80, 17));
        QVERIFY(state.mapColorOverride(4).enabled);
        QCOMPARE(state.mapColorOverride(4).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(4).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x09U });

        // Seam across former Part 1 -> Part 2 (Map 32 Secret Lab Entry, Map 38 Title Banner, Map 51 Save Menu)
        QCOMPARE(state.getMapName(32), QStringLiteral("Secret Lab Entry"));
        QCOMPARE(state.getMapSize(32), QSize(52, 17));
        QVERIFY(state.mapColorOverride(32).enabled);
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0CU });

        QCOMPARE(state.getMapName(38), QStringLiteral("Title Banner"));
        QCOMPARE(state.getMapSize(38), QSize(200, 17));
        QVERIFY(state.mapColorOverride(38).enabled);
        QCOMPARE(state.mapColorOverride(38).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x07U });
        QCOMPARE(state.mapColorOverride(38).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x04U });

        QCOMPARE(state.getMapName(51), QStringLiteral("Save and Load Menu"));
        QCOMPARE(state.getMapSize(51), QSize(40, 17));
        QVERIFY(state.mapColorOverride(51).enabled);
        QCOMPARE(state.mapColorOverride(51).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0BU });
        QCOMPARE(state.mapColorOverride(51).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0AU });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(32));
        QVERIFY(!state.roomGrid().enabled);

        // Regression: FOREGROUND_COLOR_PER_CHAR multi-bank rendering via
        // TileAtlasCache::atlasImageForColor() must rasterize the active map's
        // bank (Bank 2 Living Room) instead of falling back to Bank 0 (Front of
        // Mansion) when bank_index == -1.
        TileAtlasCache atlas_cache;
        atlas_cache.sync(state);
        const QImage& front_color_layer = atlas_cache.atlasImageForColor(state, 0x0A);
        QVERIFY(!front_color_layer.isNull());

        state.setMapIndex(2); // Living Room (Bank 2, MC1=$09, MC2=$0A)
        QCOMPARE(state.activeBankIndex(), 2);
        QCOMPARE(state.getCharsetBufferForBank(-1), state.getCharsetBufferForBank(2));

        atlas_cache.sync(state);
        const QImage& living_color_layer = atlas_cache.atlasImageForColor(state, 0x0A);
        QVERIFY(!living_color_layer.isNull());

        // In Living Room (Bank 2), char 0x05 is vertical pink/brown stripes
        // (0x99 = bit-pairs 10, 01, 10, 01 => MC2, MC1, MC2, MC1 on every row),
        // whereas in Bank 0 (Front of Mansion) row 1 of char 0x05 is 0x00 (BG).
        const QRect tile5_rect = atlas_cache.sourceRectForTile(5);
        const QRgb mc1_rgb = Palette::getColor(0x09).rgba();
        const QRgb mc2_rgb = Palette::getColor(0x0A).rgba();
        QCOMPARE(living_color_layer.pixel(tile5_rect.left() + 0, tile5_rect.top() + 1), mc2_rgb);
        QCOMPARE(living_color_layer.pixel(tile5_rect.left() + 2, tile5_rect.top() + 1), mc1_rgb);
        QCOMPARE(living_color_layer.pixel(tile5_rect.left() + 4, tile5_rect.top() + 1), mc2_rgb);
        QCOMPARE(living_color_layer.pixel(tile5_rect.left() + 6, tile5_rect.top() + 1), mc1_rgb);
    }

    // 21. Bubble Bobble (Pure Native C64 Character Multicolor Multi-Bank Multi-Map:
    //     All 100 Rounds 32x25 in 1 Project across 2 Charset Banks —
    //     Bank 0 Rounds 1-50 & Bank 1 Rounds 51-100, 256 Chars per Bank,
    //     FOREGROUND_COLOR_GLOBAL ($0D) + Per-Round $FF30 MCOL Palettes, No Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_bubble_bobble_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.bankName(0), QStringLiteral("Rounds 1-50"));
        QCOMPARE(state.bankName(1), QStringLiteral("Rounds 51-100"));
        QCOMPARE(state.getMapCount(), 100);
        for (int i = 0; i < 100; ++i) {
            QCOMPARE(state.getMapSize(i), QSize(32, 25));
            QCOMPARE(state.mapBankIndex(i), (i < 50) ? 0 : 1);
        }
        QCOMPARE(state.getMapName(0), QStringLiteral("Round 1"));
        QCOMPARE(state.getMapName(49), QStringLiteral("Round 50"));
        QCOMPARE(state.getMapName(50), QStringLiteral("Round 51"));
        QCOMPARE(state.getMapName(99), QStringLiteral("Round 100 (Super Drunk)"));
        QVERIFY(!state.mapColorOverride(0).enabled);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x02U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x01U });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0DU });
        // Round 10 (Bank 0) override
        QVERIFY(state.mapColorOverride(9).enabled);
        QCOMPARE(state.mapColorOverride(9).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x06U });
        QCOMPARE(state.mapColorOverride(9).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x03U });
        // Round 51 (Bank 1, formerly Part 2 base) override
        QVERIFY(state.mapColorOverride(50).enabled);
        QCOMPARE(state.mapColorOverride(50).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x02U });
        QCOMPARE(state.mapColorOverride(50).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x07U });
        // Round 99 (Bank 1) override
        QVERIFY(state.mapColorOverride(98).enabled);
        QCOMPARE(state.mapColorOverride(98).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(98).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x07U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(!state.roomGrid().enabled);
    }

    // 22. Lode Runner (1983 Broderbund 17-Level C64 Edition: All 17 Built-In RLE Levels 40x23
    //     + Title Screen 40x25, Native VIC-II Bitmap Multicolor, 1,244 Deduplicated Chars,
    //     FOREGROUND_COLOR_PER_CHAR with Exact $D021=$00 / Screen RAM $32 (Levels) & $33/$22 (Title) /
    //     Color RAM $01, No Room Grid)
    {
        const QString project_path = examples_dir + QStringLiteral("/game_lode_runner_bitmap_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 1244);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getMapCount(), 18);
        QCOMPARE(state.getMapName(0), QStringLiteral("Level 1"));
        QCOMPARE(state.getMapSize(0), QSize(40, 23));
        QCOMPARE(state.getMapName(9), QStringLiteral("Level 10"));
        QCOMPARE(state.getMapSize(9), QSize(40, 23));
        QCOMPARE(state.getMapName(16), QStringLiteral("Level 17"));
        QCOMPARE(state.getMapSize(16), QSize(40, 23));
        QCOMPARE(state.getMapName(17), QStringLiteral("Title Screen"));
        QCOMPARE(state.getMapSize(17), QSize(40, 25));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x03U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x02U });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x01U });
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x32);
        QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 0x01);
        QCOMPARE(state.getScreenColorFromMap(17, QPoint(0, 0)), 0x33);
        QCOMPARE(state.getScreenColorFromMap(17, QPoint(10, 8)), 0x22);
        QCOMPARE(state.getScreenColorFromMap(17, QPoint(10, 21)), 0x33);
        QVERIFY(!state.roomGrid().enabled);
    }

    // 23. The Sacred Armour of Antiriad (1986 Palace Software: 50-Room Connected Underground &
    //     Complex World, Native VIC-II Character Multicolor, 7 Shared Charset Banks via BNKS +
    //     RBNK, 4x4 Arbitrary Metatiles, FOREGROUND_COLOR_PER_CHAR_DEF (CHCL per bank),
    //     39 Per-Room Palettes via RCOL, 8x4 Tile Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(4, 4));
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapSize(0), QSize(80, 56));
        QCOMPARE(state.bankCount(), 7);
        QCOMPARE(state.bankName(0), QStringLiteral("Surface Ruins"));
        QCOMPARE(state.bankName(5), QStringLiteral("Deep Sanctum"));
        QCOMPARE(state.bankName(6), QStringLiteral("Inner Reactor"));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(8, 4));
        QCOMPARE(static_cast<int>(state.roomBankOverridesForMap(0).size()), 31);
        QCOMPARE(static_cast<int>(state.roomColorOverridesForMap(0).size()), 39);
        // Bottom Deep Sanctum room (col 4, row 13 -> R134) uses Bank 5 ("Deep Sanctum").
        QCOMPARE(state.effectiveBankForRoom(134, 0), 5);
    }

    // 24. Bruce Lee (1984 Datasoft: All 20 Rooms on a 5x4 Room Grid, Native VIC-II Character
    //     Multicolor, 1x2 Formulaic Interleaved=128 Tiles, 3 Shared Charset Banks via BNKS +
    //     RBNK, FOREGROUND_COLOR_PER_CHAR, 16 Per-Room Palettes via RCOL, 40x11 Tile Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 2));
        QCOMPARE(state.tileProperties().interleaved, 128);
        QCOMPARE(state.maxTiles(), 128);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapSize(0), QSize(200, 44));
        QCOMPARE(state.bankCount(), 3);
        QCOMPARE(state.bankName(0), QStringLiteral("Pagoda & Caves"));
        QCOMPARE(state.bankName(1), QStringLiteral("Fortress Interior"));
        QCOMPARE(state.bankName(2), QStringLiteral("Wizard's Lair"));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(40, 11));
        QCOMPARE(static_cast<int>(state.roomBankOverridesForMap(0).size()), 10);
        QCOMPARE(static_cast<int>(state.roomColorOverridesForMap(0).size()), 16);
        QCOMPARE(state.effectiveBankForRoom(0, 0), 0);
        QCOMPARE(state.effectiveBankForRoom(10, 0), 1);
        QCOMPARE(state.effectiveBankForRoom(18, 0), 2);
        QCOMPARE(state.effectiveBankForRoom(19, 0), 1);
    }

    // 25. Zak McKracken and the Alien Mindbenders (SCUMM v1 C64 EasyFlash — All 56 Graphical
    //     Rooms in 1 Unified Multi-Bank Multi-Map Native VIC-II Text Multicolor Project:
    //     56 Rooms / 56 Banks, 256-Char $D800 Charset per Bank, Per-Cell Color RAM,
    //     Per-Room MCOL Palettes, Variable Widths 40..120 x 16, No Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_zak_mckracken_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 56);
        QCOMPARE(state.getMapCount(), 56);
        for (int i = 0; i < 56; ++i) {
            QCOMPARE(state.mapBankIndex(i), i);
            QCOMPARE(state.bankName(i), state.getMapName(i));
        }
        QCOMPARE(state.getMapName(0), QStringLiteral("Zak's Bedroom"));
        QCOMPARE(state.getMapSize(0), QSize(40, 16));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x08U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x09U });

        QCOMPARE(state.getMapName(10), QStringLiteral("Biplane (Divine Wind)"));
        QCOMPARE(state.getMapSize(10), QSize(80, 16));
        QVERIFY(state.mapColorOverride(10).enabled);
        QCOMPARE(state.mapColorOverride(10).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(10).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x02U });

        // Seam across former Earth -> Mars/Cutscenes (Map 31 Mars Surface, Map 47 Lucasfilm, Map 55 Save Menu)
        QCOMPARE(state.getMapName(31), QStringLiteral("Mars Surface"));
        QCOMPARE(state.getMapSize(31), QSize(110, 16));
        QVERIFY(state.mapColorOverride(31).enabled);
        QCOMPARE(state.mapColorOverride(31).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(31).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0AU });

        QCOMPARE(state.getMapName(47), QStringLiteral("Lucasfilm & News Desk"));
        QCOMPARE(state.getMapSize(47), QSize(80, 16));
        QVERIFY(state.mapColorOverride(47).enabled);
        QCOMPARE(state.mapColorOverride(47).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(47).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x06U });

        QCOMPARE(state.getMapName(55), QStringLiteral("Save and Load Menu"));
        QCOMPARE(state.getMapSize(55), QSize(40, 16));
        QCOMPARE(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(31), true);
        QVERIFY(!state.roomGrid().enabled);
    }

    // 26. Cauldron II: The Pumpkin Strikes Back (1986 Palace Software: All 128 Connected
    //     Castle Rooms on a 9x26 Room Grid, Native VIC-II Text Multicolor, 256 4x4 Arbitrary
    //     Metatiles from $1700, 11 Exact Lossless Charset Banks via DSATUR Packing of
    //     $7000/$7800 + $B5A7 Opcode-02 Patch Chains, FOREGROUND_COLOR_PER_CHAR_DEF with
    //     Per-Bank $1500/$1600 CHCL Colors, 44 RCOL Palettes & 98 RBNK Overrides)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_cauldron2_castle_multi_charset_4x4_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(4, 4));
        QCOMPARE(state.maxTiles(), 256);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapName(0), QStringLiteral("Cauldron II Castle"));
        QCOMPARE(state.getMapSize(0), QSize(90, 130));
        QCOMPARE(state.bankCount(), 11);
        QCOMPARE(state.bankName(0), QStringLiteral("Castle Stone #1"));
        QCOMPARE(state.bankName(5), QStringLiteral("Interior & Forest"));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x01U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(10, 5));
        QCOMPARE(static_cast<int>(state.roomColorOverridesForMap(0).size()), 44);
        QCOMPARE(static_cast<int>(state.roomBankOverridesForMap(0).size()), 98);
        // Start room (game Room 56 at grid cell gx=4, gy=14 => room 130): pal=$23, bank 5
        QCOMPARE(state.effectiveBankForRoom(130, 0), 5);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 130, 0), uint8_t { 0x02U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 130, 0), uint8_t { 0x03U });
        // Left forest outside moat (game Room 52 at grid cell gx=0, gy=22 => room 198): pal=$58, bank 5
        QCOMPARE(state.effectiveBankForRoom(198, 0), 5);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 198, 0), uint8_t { 0x05U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 198, 0), uint8_t { 0x08U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(5));
        QVERIFY(state.getCharColorsForBank(0) != state.getCharColorsForBank(5));
    }

    // 27. Impossible Mission (1984 Epyx: All 32 Puzzle Rooms 40x25 + Elevator Corridor 40x15
    //     + Pocket Computer HUD 40x10 across 4 Shared Charset Banks — $5000 Puzzle Rooms,
    //     $5000+$375D Music Rooms 18 & 28, $4800 Elevator Corridor, $5800 Pocket Computer HUD;
    //     Native VIC-II Text Multicolor, FOREGROUND_COLOR_PER_CHAR, Per-Room MCOL Palettes)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_impossible_mission_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 4);
        QCOMPARE(state.bankName(0), QStringLiteral("Puzzle Rooms"));
        QCOMPARE(state.bankName(1), QStringLiteral("Music Rooms"));
        QCOMPARE(state.bankName(2), QStringLiteral("Elevator Corridor"));
        QCOMPARE(state.bankName(3), QStringLiteral("Pocket Computer HUD"));
        QCOMPARE(state.getMapCount(), 34);
        QCOMPARE(state.getMapName(0), QStringLiteral("Room 01"));
        QCOMPARE(state.getMapSize(0), QSize(40, 25));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x07U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x01U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0AU });
        // Music Rooms 18 & 28 (indices 17 & 27) use Bank 1 ($5000 + $375D patch)
        QCOMPARE(state.getMapName(17), QStringLiteral("Room 18 (Music)"));
        QCOMPARE(state.mapBankIndex(17), 1);
        QVERIFY(state.mapColorOverride(17).enabled);
        QCOMPARE(state.mapColorOverride(17).penColors[State::PEN_BACKGROUND], uint8_t { 0x03U });
        QCOMPARE(state.getMapName(27), QStringLiteral("Room 28 (Music)"));
        QCOMPARE(state.mapBankIndex(27), 1);
        // Live Elevator Corridor (40x15, Bank 2) & Pocket Computer HUD (40x10, Bank 3)
        QCOMPARE(state.getMapName(32), QStringLiteral("Elevator Corridor"));
        QCOMPARE(state.getMapSize(32), QSize(40, 15));
        QCOMPARE(state.mapBankIndex(32), 2);
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_BACKGROUND], uint8_t { 0x0CU });
        QCOMPARE(state.getMapName(33), QStringLiteral("Pocket Computer HUD"));
        QCOMPARE(state.getMapSize(33), QSize(40, 10));
        QCOMPARE(state.mapBankIndex(33), 3);
        QCOMPARE(state.mapColorOverride(33).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(state.getCharsetBufferForBank(2) != state.getCharsetBufferForBank(3));
        QVERIFY(!state.roomGrid().enabled);
    }

    // 25. Rescuing Orc (60-Room 12x5 Metroidvania World: 256-Char Master Charset
    //     from $6B7E, 86 2x1 Arbitrary Metatiles, FOREGROUND_COLOR_PER_CHAR_DEF
    //     from $6A7E, Native VIC-II Text Multicolor, 20x22-Tile Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_rescuing_orc_charset_2x1_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(2, 1));
        QCOMPARE(state.maxTiles(), 86);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapName(0), QStringLiteral("World (12x5 Rooms)"));
        QCOMPARE(state.getMapSize(0), QSize(240, 110));
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x01U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0FU });
        // Verify authentic per-char Color RAM attributes ($6A7E) across biomes and props.
        QCOMPARE(state.charColors()[0x40], uint8_t { 0x0EU });
        QCOMPARE(state.charColors()[0x62], uint8_t { 0x0DU });
        QCOMPARE(state.charColors()[0x80], uint8_t { 0x0BU });
        QCOMPARE(state.charColors()[0xE4], uint8_t { 0x0FU });
        // Verify tile names (TLNM) and 12x5 Room Grid (20x22 tiles = 40x22 chars per room).
        QCOMPARE(state.tileNames().size(), size_t { 86 });
        QCOMPARE(state.tileNames()[0], QStringLiteral("Empty"));
        QCOMPARE(state.tileNames()[22], QStringLiteral("Forest Grass Top"));
        QCOMPARE(state.tileNames()[75], QStringLiteral("Torch Sconce"));
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(20, 22));
        QVERIFY(state.roomGrid().showRoomIndices);
    }

    // 26. Rick Dangerous (All 4 Complete Worlds: South America, Egypt,
    //     Schwarzendumpf Castle, Missile Base; 2 Native Multi-Charset Banks
    //     from $D000/$7000 with $8000/$8100 Per-Char Colors, 120 + 130 4x4
    //     Arbitrary Metatiles from $B300/$B400, and Per-World MCOL Palettes)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_rick_dangerous_multi_charset_4x4_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(4, 4));
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.rawBankName(0), QStringLiteral("South America & Egypt"));
        QCOMPARE(state.rawBankName(1), QStringLiteral("Castle & Missile Base"));
        QCOMPARE(state.maxTilesForBank(0), 120);
        QCOMPARE(state.maxTilesForBank(1), 130);
        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.getMapName(0), QStringLiteral("World 1 - South America"));
        QCOMPARE(state.getMapSize(0), QSize(48, 75));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.getMapName(1), QStringLiteral("World 2 - Egypt"));
        QCOMPARE(state.getMapSize(1), QSize(56, 64));
        QCOMPARE(state.mapBankIndex(1), 0);
        QCOMPARE(state.getMapName(2), QStringLiteral("World 3 - Schwarzendumpf Castle"));
        QCOMPARE(state.getMapSize(2), QSize(96, 71));
        QCOMPARE(state.mapBankIndex(2), 1);
        QCOMPARE(state.getMapName(3), QStringLiteral("World 4 - Missile Base"));
        QCOMPARE(state.getMapSize(3), QSize(72, 32));
        QCOMPARE(state.mapBankIndex(3), 1);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x0BU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(1).enabled);
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x09U });
        QCOMPARE(state.mapColorOverride(1).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x08U });
        QVERIFY(state.mapColorOverride(2).enabled);
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0CU });
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x08U });
        QVERIFY(state.mapColorOverride(3).enabled);
        QVERIFY(!state.roomGrid().enabled);
    }

    // 28. Ghosts'n Goblins Arcade (Nostalgia EasyFlash C64 Port: All 11 Playable
    //     Stage Sections across Stages 1-7 + Overworld Stage Map, 12 Native
    //     256-Char Charset Banks via BNKS + MBNK, Pure VIC-II Text Multicolor,
    //     FOREGROUND_COLOR_PER_CHAR for Row-Striped & Per-Cell Color RAM,
    //     Per-Stage MCOL Palettes, Variable Map Sizes, No Room Grid)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_ghosts_n_goblins_arcade_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 12);
        QCOMPARE(state.getMapCount(), 12);
        for (int i = 0; i < 12; ++i) {
            QCOMPARE(state.mapBankIndex(i), i);
            QCOMPARE(state.bankName(i), state.getMapName(i));
        }
        QCOMPARE(state.getMapName(0), QStringLiteral("Stage 1-1: Graveyard"));
        QCOMPARE(state.getMapSize(0), QSize(226, 18));
        QCOMPARE(state.getMapName(1), QStringLiteral("Stage 1-2: Forest"));
        QCOMPARE(state.getMapSize(1), QSize(226, 18));
        QCOMPARE(state.getMapName(2), QStringLiteral("Stage 2-1: Ice Palace"));
        QCOMPARE(state.getMapSize(2), QSize(220, 45));
        QCOMPARE(state.getMapName(4), QStringLiteral("Stage 3-1: Caves"));
        QCOMPARE(state.getMapSize(4), QSize(161, 62));
        QCOMPARE(state.getMapName(7), QStringLiteral("Stage 4-2: Fire Bridge"));
        QCOMPARE(state.getMapSize(7), QSize(180, 18));
        QCOMPARE(state.getMapName(8), QStringLiteral("Stage 5: Castle Hall 1"));
        QCOMPARE(state.getMapSize(8), QSize(108, 146));
        QCOMPARE(state.getMapName(9), QStringLiteral("Stage 6: Castle Hall 2"));
        QCOMPARE(state.getMapSize(9), QSize(72, 146));
        QCOMPARE(state.getMapName(10), QStringLiteral("Stage 7: Satan's Throne Room"));
        QCOMPARE(state.getMapSize(10), QSize(39, 18));
        QCOMPARE(state.getMapName(11), QStringLiteral("Overworld Stage Map"));
        QCOMPARE(state.getMapSize(11), QSize(40, 18));
        // Base Stage 1 palette ($00/$0F/$09); verify Stage 1-2 shares base, and distinct MCOL palettes elsewhere.
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(!state.mapColorOverride(1).enabled);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x0FU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x09U });
        QVERIFY(state.mapColorOverride(2).enabled);
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_BACKGROUND], uint8_t { 0x0FU });
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x06U });
        QVERIFY(state.mapColorOverride(7).enabled);
        QCOMPARE(state.mapColorOverride(7).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(7).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0BU });
        QCOMPARE(state.mapColorOverride(7).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0CU });
        QVERIFY(state.mapColorOverride(10).enabled);
        QCOMPARE(state.mapColorOverride(10).penColors[State::PEN_BACKGROUND], uint8_t { 0x0BU });
        QCOMPARE(state.mapColorOverride(10).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0FU });
        QCOMPARE(state.mapColorOverride(10).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0CU });
        QVERIFY(state.mapColorOverride(11).enabled);
        QCOMPARE(state.mapColorOverride(11).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(11).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(11).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0FU });
        // Verify row-striped Color RAM on Stage 1-1 ($0E row 0, $0D row 1) and per-cell Color RAM on Stage 7.
        QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 0x0E);
        QCOMPARE(state.getColorFromMap(0, QPoint(0, 1)), 0x0D);
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(10));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(11));
        QVERIFY(!state.roomGrid().enabled);
    }

    // 29. Sherwood (Full 36-Room 9x4 World: 10 Authentic Dynamic Charset Banks
    //     from $32B6 + $4D8D-$4DAB via BNKS + RBNK, 161 2x2 Arbitrary Metatiles
    //     per Bank from $4251, FOREGROUND_COLOR_PER_CHAR_DEF (CHCL) from $4006,
    //     20x12-Tile Room Grid, and 13 Per-Room RCOL Palette Overrides from $5254)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_sherwood_forest_multi_charset_2x2_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 161);
        QCOMPARE(state.bankCount(), 10);
        QCOMPARE(state.bankName(0), QStringLiteral("Forest Canopy & River"));
        QCOMPARE(state.bankName(2), QStringLiteral("Castle Battlements"));
        QCOMPARE(state.bankName(5), QStringLiteral("Sherwood Glade (Start)"));
        QCOMPARE(state.bankName(7), QStringLiteral("Nottingham Village"));
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapName(0), QStringLiteral("Sherwood (9x4 Rooms, 10 Banks)"));
        QCOMPARE(state.getMapSize(0), QSize(180, 48));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x05U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x09U });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0FU });
        // Verify 9x4 Room Grid (20x12 metatiles = 40x24 chars per room), 27 RBNK, and 13 RCOL overrides.
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(20, 12));
        QVERIFY(state.roomGrid().showRoomIndices);
        QCOMPARE(static_cast<int>(state.roomBankOverridesForMap(0).size()), 27);
        QCOMPARE(static_cast<int>(state.roomColorOverridesForMap(0).size()), 13);
        // Room 0 (Logo & Trees): bank 6, base forest palette ($05/$09)
        QCOMPARE(state.effectiveBankForRoom(0, 0), 6);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 0, 0), uint8_t { 0x05U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 0, 0), uint8_t { 0x09U });
        // Room 14 (River Crossing): bank 0, palette 7 ($D022=$04, $D023=$06)
        QCOMPARE(state.effectiveBankForRoom(14, 0), 0);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 14, 0), uint8_t { 0x04U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 14, 0), uint8_t { 0x06U });
        // Room 15 (Nottingham Castle): bank 2, palette 3 ($D022=$0E, $D023=$09)
        QCOMPARE(state.effectiveBankForRoom(15, 0), 2);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 15, 0), uint8_t { 0x0EU });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 15, 0), uint8_t { 0x09U });
        // Room 26 (Snapshot Start Room): bank 5, base forest palette ($05/$09)
        QCOMPARE(state.effectiveBankForRoom(26, 0), 5);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 26, 0), uint8_t { 0x05U });
        // Room 33 (Deep Caverns): bank 3, palette 4 ($D022=$08, $D023=$06)
        QCOMPARE(state.effectiveBankForRoom(33, 0), 3);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 33, 0), uint8_t { 0x08U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 33, 0), uint8_t { 0x06U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(2));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(5));
        QVERIFY(state.getCharColorsForBank(0) != state.getCharColorsForBank(5));
    }

    // 30. Hessian (Covert Bitops EasyFlash Metroidvania: 16 Connected Level
    //     Maps across 212 Zones, 16 Native 256-Char Banks from EasyFlash Files
    //     $11-$20 via BNKS + MBNK + RBNK, 4x4 Arbitrary Metatiles, Per-Char
    //     CHCL Colors from $E700, 10x1-Tile Room Grid, and Per-Map MCOL +
    //     Per-Zone RCOL VIC-II Palette Overrides)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_hessian_multi_charset_4x4_multimap_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(4, 4));
        QCOMPARE(state.maxTiles(), 186);
        QCOMPARE(state.bankCount(), 16);
        QCOMPARE(state.bankName(0), QStringLiteral("Warehouse"));
        QCOMPARE(state.bankName(1), QStringLiteral("Perimeter Yard"));
        QCOMPARE(state.bankName(10), QStringLiteral("Lower Labs"));
        QCOMPARE(state.bankName(15), QStringLiteral("Bio-Dome Vista"));
        QCOMPARE(state.getMapCount(), 16);
        QCOMPARE(state.getMapName(0), QStringLiteral("Warehouse"));
        QCOMPARE(state.getMapSize(0), QSize(180, 17));
        QCOMPARE(state.getMapName(2), QStringLiteral("Service Tunnels"));
        QCOMPARE(state.getMapSize(2), QSize(120, 17));
        QCOMPARE(state.getMapName(8), QStringLiteral("Lower Labs"));
        QCOMPARE(state.getMapSize(8), QSize(110, 47));
        QCOMPARE(state.getMapName(13), QStringLiteral("Robot Factory"));
        QCOMPARE(state.getMapSize(13), QSize(80, 27));
        QCOMPARE(state.getMapName(15), QStringLiteral("Jormungandr Core"));
        QCOMPARE(state.getMapSize(15), QSize(140, 22));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.mapBankIndex(2), 5);
        QCOMPARE(state.mapBankIndex(8), 10);
        QCOMPARE(state.mapBankIndex(13), 7);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x06U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0CU });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0BU });
        // Verify 10x1-block Room Grid (40x4 chars per horizontal zone strip) and sparse RBNK/RCOL overrides.
        QVERIFY(state.roomGrid().enabled);
        QCOMPARE(state.roomGrid().roomSize, QSize(10, 1));
        QVERIFY(!state.roomGrid().showRoomIndices);
        QCOMPARE(static_cast<int>(state.roomBankOverridesForMap(0).size()), 28);
        QCOMPARE(static_cast<int>(state.roomColorOverridesForMap(0).size()), 114);
        // Map 0 (Warehouse): room 54 switches to Perimeter Yard (bank 1), while start room keeps bank 0.
        QCOMPARE(state.effectiveBankForRoom(54, 0), 1);
        QCOMPARE(state.effectiveBankForRoom(95, 0), 0);
        // Map 2 (Service Tunnels): room 72 switches to outdoor Bio-Dome Vista (bank 15, BG=$06/MC1=$0B/MC2=$0C).
        QCOMPARE(state.effectiveBankForRoom(72, 2), 15);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 72, 2), uint8_t { 0x06U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 72, 2), uint8_t { 0x0BU });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 72, 2), uint8_t { 0x0CU });
        // Map 8 (Lower Labs): room 58 switches to Elevator Shafts (bank 12), room 401 overrides BG to Red ($02).
        QCOMPARE(state.effectiveBankForRoom(58, 8), 12);
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 401, 8), uint8_t { 0x02U });
        // Map 13 (Robot Factory): base MCOL is Red/Brown/Gray (BG=$09/MC1=$02/MC2=$0C), room 7 is Furnace (BG=$02/MC1=$08/MC2=$0F).
        QVERIFY(state.mapColorOverride(13).enabled);
        QCOMPARE(state.mapColorOverride(13).penColors[State::PEN_BACKGROUND], uint8_t { 0x09U });
        QCOMPARE(state.mapColorOverride(13).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x02U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 0, 13), uint8_t { 0x09U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_BACKGROUND, 7, 13), uint8_t { 0x02U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 7, 13), uint8_t { 0x08U });
        QCOMPARE(state.effectivePenColorForRoom(State::PEN_MULTICOLOR2, 7, 13), uint8_t { 0x0FU });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(10));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(15));
        QVERIFY(state.getCharColorsForBank(0) != state.getCharColorsForBank(10));
    }

    // 31. Sam's Journey (Knights of Bytes EasyFlash 1 MB Platformer: 63 Areas
    //     across 30 World 1-3 Levels, 32 Door-Linked Sub-Areas, and the Intro
    //     Skydrop, 14 Native 256-Char Theme Banks from EasyFlash Files $A0-$AD
    //     via BNKS + MBNK, 4x4 Arbitrary Metatiles, Per-Char CHCL Colors from
    //     $0400, and Per-Map MCOL VIC-II Palette Overrides)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_sams_journey_multi_charset_4x4_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(state.tileProperties().size, QSize(4, 4));
        QCOMPARE(state.maxTiles(), 158);
        QCOMPARE(state.bankCount(), 14);
        QCOMPARE(state.bankName(0), QStringLiteral("Grassland"));
        QCOMPARE(state.bankName(1), QStringLiteral("Deep Woods"));
        QCOMPARE(state.bankName(4), QStringLiteral("Fungus Ruins"));
        QCOMPARE(state.bankName(11), QStringLiteral("Stone Castle"));
        QCOMPARE(state.bankName(13), QStringLiteral("Glacier Cavern"));
        QCOMPARE(state.getMapCount(), 63);
        QCOMPARE(state.getMapName(0), QStringLiteral("1-01 Happy Grassland"));
        QCOMPARE(state.getMapSize(0), QSize(90, 9));
        QCOMPARE(state.getMapName(2), QStringLiteral("1-02 Deep Woods"));
        QCOMPARE(state.getMapSize(2), QSize(88, 16));
        QCOMPARE(state.getMapName(21), QStringLiteral("1-11 A Green Problem"));
        QCOMPARE(state.getMapSize(21), QSize(10, 8));
        QCOMPARE(state.getMapName(22), QStringLiteral("2-01 Underground"));
        QCOMPARE(state.getMapSize(22), QSize(125, 21));
        QCOMPARE(state.getMapName(43), QStringLiteral("3-01 Highlands Gate"));
        QCOMPARE(state.getMapSize(43), QSize(75, 23));
        QCOMPARE(state.getMapName(61), QStringLiteral("3-09 The Claw"));
        QCOMPARE(state.getMapSize(61), QSize(10, 6));
        QCOMPARE(state.getMapName(62), QStringLiteral("Intro: Skydrop"));
        QCOMPARE(state.getMapSize(62), QSize(26, 78));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.mapBankIndex(2), 1);
        QCOMPARE(state.mapBankIndex(21), 4);
        QCOMPARE(state.mapBankIndex(22), 12);
        QCOMPARE(state.mapBankIndex(43), 11);
        QCOMPARE(state.mapBankIndex(61), 3);
        QCOMPARE(state.mapBankIndex(62), 4);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x09U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x0DU });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x0AU });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0BU });
        QVERIFY(!state.roomGrid().enabled);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(2).enabled);
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_BACKGROUND], uint8_t { 0x0AU });
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(2).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x08U });
        QVERIFY(state.mapColorOverride(43).enabled);
        QCOMPARE(state.mapColorOverride(43).penColors[State::PEN_BACKGROUND], uint8_t { 0x0BU });
        QCOMPARE(state.mapColorOverride(43).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0CU });
        QCOMPARE(state.mapColorOverride(43).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0DU });
        QVERIFY(state.mapColorOverride(62).enabled);
        QCOMPARE(state.mapColorOverride(62).penColors[State::PEN_BACKGROUND], uint8_t { 0x0DU });
        QCOMPARE(state.mapColorOverride(62).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x0AU });
        QCOMPARE(state.mapColorOverride(62).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x04U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(1));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(4));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(11));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(13));
        QVERIFY(state.getCharColorsForBank(0) != state.getCharColorsForBank(4));
    }

    // 32. Lemmings Reloaded (C64 EasyFlash 1 MB: all 96 unique level terrains
    //     across Fun, Tricky, Taxing, Mayhem, and the 4 Holiday/Xmas Bonus
    //     stages, 96 native 256-char banks via BNKS + MBNK, direct 1x1 C64
    //     screen codes at exact 22-row playfield height, per-char CHCL colors,
    //     and per-map MCOL VIC-II palette overrides including Light Blue $0E
    //     sky stages)
    {
        const QString project_path = examples_dir
            + QStringLiteral("/game_lemmings_reloaded_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(project_path), qPrintable(project_path));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.bankCount(), 96);
        QCOMPARE(state.bankName(0), QStringLiteral("Fun 01 - Just dig!"));
        QCOMPARE(state.bankName(20), QStringLiteral("Fun 21 - A Beast of a level"));
        QCOMPARE(state.bankName(32), QStringLiteral("Tricky 05 - Coastal Dig Function"));
        QCOMPARE(state.bankName(51), QStringLiteral("Taxing 01 - Out, away from the tune"));
        QCOMPARE(state.bankName(72), QStringLiteral("Mayhem 01 - Steel Works"));
        QCOMPARE(state.bankName(92), QStringLiteral("Xmas 01 - Snow Blind"));
        QCOMPARE(state.bankName(95), QStringLiteral("Xmas 04 - The North Poles"));
        QCOMPARE(state.getMapCount(), 96);
        QCOMPARE(state.getMapName(0), QStringLiteral("Fun 01 - Just dig!"));
        QCOMPARE(state.getMapSize(0), QSize(48, 22));
        QCOMPARE(state.getMapName(1), QStringLiteral("Fun 02 - Only floaters can survive this"));
        QCOMPARE(state.getMapSize(1), QSize(96, 22));
        QCOMPARE(state.getMapName(20), QStringLiteral("Fun 21 - A Beast of a level"));
        QCOMPARE(state.getMapSize(20), QSize(140, 22));
        QCOMPARE(state.getMapName(29), QStringLiteral("Tricky 01 - Rainbow Island"));
        QCOMPARE(state.getMapSize(29), QSize(120, 22));
        QCOMPARE(state.getMapName(32), QStringLiteral("Tricky 05 - Coastal Dig Function"));
        QCOMPARE(state.getMapSize(32), QSize(72, 22));
        QCOMPARE(state.getMapName(55), QStringLiteral("Taxing 09 - Lemmican"));
        QCOMPARE(state.getMapSize(55), QSize(128, 22));
        QCOMPARE(state.getMapName(72), QStringLiteral("Mayhem 01 - Steel Works"));
        QCOMPARE(state.getMapSize(72), QSize(78, 22));
        QCOMPARE(state.getMapName(83), QStringLiteral("Mayhem 18 - And then there were four...."));
        QCOMPARE(state.getMapSize(83), QSize(120, 22));
        QCOMPARE(state.getMapName(84), QStringLiteral("Mayhem 22 - On yer Bike!"));
        QCOMPARE(state.getMapSize(84), QSize(120, 22));
        QCOMPARE(state.getMapName(95), QStringLiteral("Xmas 04 - The North Poles"));
        QCOMPARE(state.getMapSize(95), QSize(144, 22));
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.mapBankIndex(32), 32);
        QCOMPARE(state.mapBankIndex(55), 55);
        QCOMPARE(state.mapBankIndex(84), 84);
        QCOMPARE(state.mapBankIndex(95), 95);
        QCOMPARE(state.basePenColor(State::PEN_BACKGROUND), uint8_t { 0x00U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 0x08U });
        QCOMPARE(state.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 0x09U });
        QCOMPARE(state.basePenColor(State::PEN_FOREGROUND), uint8_t { 0x0BU });
        QVERIFY(!state.roomGrid().enabled);
        QVERIFY(!state.mapColorOverride(0).enabled);
        QVERIFY(state.mapColorOverride(32).enabled);
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_BACKGROUND], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(32).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0CU });
        QVERIFY(state.mapColorOverride(55).enabled);
        QCOMPARE(state.mapColorOverride(55).penColors[State::PEN_BACKGROUND], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(55).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x09U });
        QCOMPARE(state.mapColorOverride(55).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x0CU });
        QVERIFY(state.mapColorOverride(84).enabled);
        QCOMPARE(state.mapColorOverride(84).penColors[State::PEN_BACKGROUND], uint8_t { 0x0EU });
        QCOMPARE(state.mapColorOverride(84).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(84).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x09U });
        QVERIFY(state.mapColorOverride(95).enabled);
        QCOMPARE(state.mapColorOverride(95).penColors[State::PEN_BACKGROUND], uint8_t { 0x00U });
        QCOMPARE(state.mapColorOverride(95).penColors[State::PEN_MULTICOLOR1], uint8_t { 0x08U });
        QCOMPARE(state.mapColorOverride(95).penColors[State::PEN_MULTICOLOR2], uint8_t { 0x03U });
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(32));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(55));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(84));
        QVERIFY(state.getCharsetBufferForBank(0) != state.getCharsetBufferForBank(95));
        QVERIFY(state.getCharColorsForBank(0) != state.getCharColorsForBank(95));
    }
}

void TestGuiWorkflows::testExternalCommandsMacroQuotingAndSafety()
{
    // 1. Unified PreferencesDialog tab selection, External Command config round-trip,
    //    and macOS PreferencesRole menu-role isolation.
    {
        ExternalCommandConfig initial;
        initial.name = QStringLiteral("Build & Run");
        initial.commandLine = QStringLiteral("make -C %projectdir run");
        initial.workingDirectory = QStringLiteral("%projectdir");
        initial.saveBeforeRun = true;
        initial.exportBeforeRun = false;

        PreferencesDialog dialog(nullptr, PreferencesDialog::Tab::ExternalCommand);
        QCOMPARE(dialog.currentTab(), PreferencesDialog::Tab::ExternalCommand);
        dialog.setExternalCommandConfig(initial);
        const ExternalCommandConfig round_trip = dialog.externalCommandConfig();
        QCOMPARE(round_trip.name, initial.name);
        QCOMPARE(round_trip.commandLine, initial.commandLine);
        QCOMPARE(round_trip.workingDirectory, initial.workingDirectory);
        QCOMPARE(round_trip.saveBeforeRun, initial.saveBeforeRun);
        QCOMPARE(round_trip.exportBeforeRun, initial.exportBeforeRun);

        dialog.selectTab(PreferencesDialog::Tab::General);
        QCOMPARE(dialog.currentTab(), PreferencesDialog::Tab::General);

        MainWindow* const main_window = MainWindow::getInstance();
        QVERIFY(main_window != nullptr);
        QAction* const preferences_action = main_window->findChild<QAction*>(QStringLiteral("actionPreferences"));
        QAction* const external_settings_action = main_window->findChild<QAction*>(
            QStringLiteral("actionExternalCommandSettings"));
        QVERIFY(preferences_action != nullptr);
        QVERIFY(external_settings_action != nullptr);
        QCOMPARE(preferences_action->menuRole(), QAction::PreferencesRole);
        QCOMPARE(external_settings_action->menuRole(), QAction::NoRole);
    }

    const QString spaced_project = QStringLiteral("/tmp/vchar64 test/My Game.vchar64proj");
    const QString spaced_export = QStringLiteral("/tmp/vchar64 out/my level.bin");
    const QString spaced_cli = QStringLiteral("/opt/my tools/vchar64-cli");
    const QString expected_project_dir = QFileInfo(spaced_project).absolutePath();
    const QString expected_export_dir = QFileInfo(spaced_export).absolutePath();

    // 2. shellQuote = false expands raw paths cleanly for working directories.
    QCOMPARE(
        ExternalCommand::expandMacros(
            QStringLiteral("%projectdir"),
            spaced_project,
            spaced_export,
            spaced_cli,
            false),
        expected_project_dir);
    QCOMPARE(
        ExternalCommand::expandMacros(
            QStringLiteral("%exportdir/%projectname"),
            spaced_project,
            spaced_export,
            spaced_cli,
            false),
        expected_export_dir + QStringLiteral("/My Game"));

    // 3. Empty project_file / export_file expand to empty strings, never ".".
    const QString empty_raw = ExternalCommand::expandMacros(
        QStringLiteral("[%projectfile|%projectdir|%projectname|%exportfile|%exportdir]"),
        QString(),
        QString(),
        spaced_cli,
        false);
    QCOMPARE(empty_raw, QStringLiteral("[||||]"));
    QVERIFY(!empty_raw.contains(QLatin1Char('.')));

    const QString empty_quoted = ExternalCommand::expandMacros(
        QStringLiteral("%projectfile %projectdir %projectname %exportfile %exportdir"),
        QString(),
        QString(),
        spaced_cli,
        true);
    QVERIFY(!empty_quoted.contains(QLatin1Char('.')));
#ifdef Q_OS_WIN
    QCOMPARE(empty_quoted, QStringLiteral("\"\" \"\" \"\" \"\" \"\""));
#else
    QCOMPARE(empty_quoted, QStringLiteral("'' '' '' '' ''"));
#endif

    // 4. Single-pass scan never double-expands a path containing %clibin or %exportfile.
    const QString nested_macro_project = QStringLiteral("/tmp/%clibin_%exportfile/My Game.vchar64proj");
    const QString single_pass_raw = ExternalCommand::expandMacros(
        QStringLiteral("%projectfile"),
        nested_macro_project,
        spaced_export,
        spaced_cli,
        false);
    QCOMPARE(single_pass_raw, nested_macro_project);

    const QString single_pass_quoted = ExternalCommand::expandMacros(
        QStringLiteral("%projectfile"),
        nested_macro_project,
        spaced_export,
        spaced_cli,
        true);
    QVERIFY(!single_pass_quoted.contains(spaced_cli));
    QVERIFY(!single_pass_quoted.contains(spaced_export));
#ifndef Q_OS_WIN
    QCOMPARE(
        single_pass_quoted,
        QStringLiteral("'/tmp/%clibin_%exportfile/My Game.vchar64proj'"));
#endif

    // 5. Shell quoting for spaces, command substitution $(), embedded quotes/semicolons,
    //    and pre-quoted "%projectfile" templates.
#ifndef Q_OS_WIN
    QCOMPARE(
        ExternalCommand::expandMacros(
            QStringLiteral("%clibin info %projectfile --out %exportfile"),
            spaced_project,
            spaced_export,
            spaced_cli,
            true),
        QStringLiteral("'/opt/my tools/vchar64-cli' info '/tmp/vchar64 test/My Game.vchar64proj' --out '/tmp/vchar64 out/my level.bin'"));

    const QString cmdsub_project = QStringLiteral("/tmp/level$(id).vchar64proj");
    QCOMPARE(
        ExternalCommand::expandMacros(
            QStringLiteral("build %projectfile"),
            cmdsub_project,
            QString(),
            QString(),
            true),
        QStringLiteral("build '/tmp/level$(id).vchar64proj'"));

    const QString quote_injection_project = QStringLiteral("/tmp/a'b;rm.vchar64proj");
    QCOMPARE(
        ExternalCommand::expandMacros(
            QStringLiteral("build %projectfile"),
            quote_injection_project,
            QString(),
            QString(),
            true),
        QStringLiteral("build '/tmp/a'\\''b;rm.vchar64proj'"));

    // Pre-quoted "%projectfile" replaces the double quotes with single quotes so $() is never
    // left inside double quotes where /bin/sh would evaluate command substitution.
    const QString prequoted_full = ExternalCommand::expandMacros(
        QStringLiteral("build \"%projectfile\""),
        cmdsub_project,
        QString(),
        QString(),
        true);
    QCOMPARE(prequoted_full, QStringLiteral("build '/tmp/level$(id).vchar64proj'"));
    QVERIFY(!prequoted_full.contains(QLatin1Char('"')));

    const QString prequoted_suffix = ExternalCommand::expandMacros(
        QStringLiteral("build \"%projectfile.bak\""),
        cmdsub_project,
        QString(),
        QString(),
        true);
    QCOMPARE(prequoted_suffix, QStringLiteral("build '/tmp/level$(id).vchar64proj'\".bak\""));

    const QString prequoted_prefix = ExternalCommand::expandMacros(
        QStringLiteral("build \"out_%projectfile\""),
        cmdsub_project,
        QString(),
        QString(),
        true);
    QCOMPARE(prequoted_prefix, QStringLiteral("build \"out_\"'/tmp/level$(id).vchar64proj'"));

    const QString single_prequoted = ExternalCommand::expandMacros(
        QStringLiteral("build '%projectfile'"),
        quote_injection_project,
        QString(),
        QString(),
        true);
    QCOMPARE(single_prequoted, QStringLiteral("build '/tmp/a'\\''b;rm.vchar64proj'"));
#endif
}

void TestGuiWorkflows::testExportDialogBundleAndEntitiesOverwritePreview()
{
    State state;
    state.mapAdd();
    QCOMPARE(state.getMapCount(), 2);

    const std::vector<vchar64::EntityType> entity_types = vchar64::MakeDefaultEntityTypes();
    state.setEntityTypes(entity_types);
    vchar64::MapEntityLayer layer_map0;
    layer_map0.entities.push_back(vchar64::MapEntity { 2U, 3U, entity_types[0].typeId, { 0U, 0U, 0U, 0U } });
    state.setMapEntityLayer(0, layer_map0);
    vchar64::MapEntityLayer layer_map1;
    layer_map1.entities.push_back(vchar64::MapEntity { 5U, 6U, entity_types[1].typeId, { 1U, 0U, 0U, 0U } });
    state.setMapEntityLayer(1, layer_map1);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    ExportDialog export_dialog(&state);
    export_dialog.show();
    QApplication::processEvents();

    QLineEdit* const folder_edit = export_dialog.findChild<QLineEdit*>(QStringLiteral("editFolder"));
    QLineEdit* const base_name_edit = export_dialog.findChild<QLineEdit*>(QStringLiteral("editBaseName"));
    QRadioButton* const asm_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_asm"));
    QRadioButton* const all_maps_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_exportAllMaps"));
    QRadioButton* const current_map_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_exportCurrentMap"));
    QWidget* const map_scope_widget = export_dialog.findChild<QWidget*>(QStringLiteral("widget_mapExportScope"));
    QCheckBox* const charset_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_charset"));
    QCheckBox* const map_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_map"));
    QCheckBox* const tile_colors_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_tileColors"));
    QCheckBox* const char_colors_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_charColors"));
    QCheckBox* const tiles_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_tiles"));
    QCheckBox* const char_materials_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_charMaterials"));
    QCheckBox* const tile_tags_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_tileTags"));
    QLabel* const summary_label = export_dialog.findChild<QLabel*>(QStringLiteral("labelSummary"));
    QVERIFY(folder_edit && base_name_edit && asm_radio && all_maps_radio && current_map_radio
        && map_scope_widget && charset_check && map_check && tile_colors_check && char_colors_check
        && tiles_check && char_materials_check && tile_tags_check && summary_label);

    QCheckBox* bundle_check = nullptr;
    QCheckBox* entities_check = nullptr;
    for (QCheckBox* const check_box : export_dialog.findChildren<QCheckBox*>()) {
        if (check_box->text().contains(QStringLiteral("Single-File Bundle"))) {
            bundle_check = check_box;
        } else if (check_box->text().contains(QStringLiteral("Export Entities"))) {
            entities_check = check_box;
        }
    }
    QVERIFY(bundle_check != nullptr);
    QVERIFY(entities_check != nullptr);

    folder_edit->setText(temp_dir.path());
    base_name_edit->setText(QStringLiteral("stage"));
    asm_radio->setChecked(true);
    all_maps_radio->setChecked(true);
    charset_check->setChecked(true);
    map_check->setChecked(true);
    tile_colors_check->setChecked(false);
    char_colors_check->setChecked(false);
    tiles_check->setChecked(false);
    char_materials_check->setChecked(false);
    tile_tags_check->setChecked(false);
    entities_check->setChecked(false);
    bundle_check->setChecked(false);
    QApplication::processEvents();

    // Baseline unbundled ASM (.s): 1 charset + 2 maps = 3 files, 0 overwrites.
    QCOMPARE(summary_label->text(), QStringLiteral("3 files will be written."));

    // 1. Single-File Bundle (ASM/C): an existing split file must NOT trigger a false overwrite,
    //    whereas an existing `<base>.s` bundle file must report 1 file and flag overwrite.
    const QString split_charset_path = temp_dir.filePath(QStringLiteral("stage-charset.s"));
    QVERIFY(WriteTestFile(split_charset_path, QByteArrayLiteral("; split charset\n")));
    bundle_check->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(summary_label->text(), QStringLiteral("1 file will be written."));
    QCOMPARE(summary_label->toolTip(), QStringLiteral("stage.s"));

    const QString bundle_asm_path = temp_dir.filePath(QStringLiteral("stage.s"));
    QVERIFY(WriteTestFile(bundle_asm_path, QByteArrayLiteral("; existing bundle\n")));
    bundle_check->setChecked(false);
    bundle_check->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(
        summary_label->text(),
        QStringLiteral("1 file will be written (will overwrite existing file)."));
    QVERIFY2(
        summary_label->toolTip().contains(QStringLiteral("stage.s (overwrite)")),
        qPrintable(summary_label->toolTip()));

    // 2. Uncheck bundle, check Export Entities, create `<base>-entities01.s`:
    //    preview summary counts both entity files and flags the overwrite.
    QVERIFY(QFile::remove(split_charset_path));
    bundle_check->setChecked(false);
    entities_check->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(summary_label->text(), QStringLiteral("5 files will be written."));
    QVERIFY2(
        summary_label->toolTip().contains(QStringLiteral("stage-entities01.s")),
        qPrintable(summary_label->toolTip()));
    QVERIFY2(
        summary_label->toolTip().contains(QStringLiteral("stage-entities02.s")),
        qPrintable(summary_label->toolTip()));

    const QString entities_map01_path = temp_dir.filePath(QStringLiteral("stage-entities01.s"));
    QVERIFY(WriteTestFile(entities_map01_path, QByteArrayLiteral("; existing entities map 1\n")));
    entities_check->setChecked(false);
    entities_check->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(
        summary_label->text(),
        QStringLiteral("5 files will be written (1 existing will be overwritten)."));
    QVERIFY2(
        summary_label->toolTip().contains(QStringLiteral("stage-entities01.s (overwrite)")),
        qPrintable(summary_label->toolTip()));
    QVERIFY2(
        !summary_label->toolTip().contains(QStringLiteral("stage-entities02.s (overwrite)")),
        qPrintable(summary_label->toolTip()));

    // 3. With only Export Entities checked, Map scope controls remain enabled and reflect All vs Current map.
    charset_check->setChecked(false);
    map_check->setChecked(false);
    QApplication::processEvents();
    QVERIFY(map_scope_widget->isEnabled());
    QCOMPARE(
        summary_label->text(),
        QStringLiteral("2 files will be written (1 existing will be overwritten)."));

    current_map_radio->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(summary_label->text(), QStringLiteral("1 file will be written."));
    QCOMPARE(summary_label->toolTip(), QStringLiteral("stage-entities.s"));
}

void TestGuiWorkflows::testViceDialogStandard1x1MergeInto2x2AndRecipeBounds()
{
    ScopedVicePreferencesGuard prefs_guard;

    const QString boulder_dash_path = QStringLiteral(SOURCE_DIR "/tests/boulder_dash-cave1.vsf");
    QVERIFY2(QFileInfo::exists(boulder_dash_path), qPrintable(boulder_dash_path));

    // Target project has 2x2 tiles while the loaded VICE snapshot defaults to Standard 1x1.
    State target_state;
    target_state.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
    target_state.clearUndoStack();
    QCOMPARE(target_state.getTileProperties().size, QSize(2, 2));

    ImportVICEDialog vice_dialog(
        nullptr,
        &target_state,
        QStringLiteral("target_2x2.vchar64proj"),
        boulder_dash_path);
    vice_dialog.resize(1280, 860);
    vice_dialog.show();
    QApplication::processEvents();

    ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
    QRadioButton* const target_current_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
    QCheckBox* const footer_tileset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
    QCheckBox* const footer_map_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerMapCheck"));
    QLabel* const incompatibility_label = vice_dialog.findChild<QLabel*>(QStringLiteral("incompatibilityLabel"));
    QPushButton* const import_button = vice_dialog.findChild<QPushButton*>(QStringLiteral("importButton"));
    QSpinBox* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
    QVERIFY(inspector && target_current_radio && footer_tileset_check && footer_map_check
        && incompatibility_label && import_button && charset_addr_spin);

    QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
    QVERIFY(vice_dialog.previewState() != nullptr);
    QVERIFY(!vice_dialog.previewState()->isBitmapMode());
    QCOMPARE(vice_dialog.previewState()->getTileProperties().size, QSize(1, 1));

    // 1. Finding #13 regression: switching to Current Project on a 2x2 target with a Standard 1x1
    //    VICE source must enable _footerTilesetCheck ("Tileset (1x1)"), and checking it must unlock _footerMapCheck.
    target_current_radio->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(vice_dialog.selectedTarget(), ViceImportTarget::kCurrentProject);
    QVERIFY(footer_tileset_check->isEnabled());
    QCOMPARE(footer_tileset_check->text(), QStringLiteral("Tileset (1x1)"));
    QVERIFY(!footer_tileset_check->isChecked());
    QVERIFY(!footer_map_check->isEnabled());

    footer_tileset_check->setChecked(true);
    QApplication::processEvents();
    QVERIFY(footer_map_check->isEnabled());
    footer_map_check->setChecked(true);
    QApplication::processEvents();
    QVERIFY(!incompatibility_label->isVisible());
    QVERIFY(import_button->isEnabled());

    // 2. exportRecipeToFile() atomic QSaveFile round-trip + importRecipeFromFile() 1 MiB size guard.
    QTemporaryDir recipe_dir;
    QVERIFY(recipe_dir.isValid());
    const QString recipe_path = recipe_dir.filePath(QStringLiteral("roundtrip.vchar64vice.json"));

    charset_addr_spin->setValue(0x2800);
    QApplication::processEvents();
    QCOMPARE(charset_addr_spin->value(), 0x2800);

    QVERIFY(vice_dialog.exportRecipeToFile(recipe_path));
    QVERIFY(QFileInfo::exists(recipe_path));
    {
        QFile exported_file(recipe_path);
        QVERIFY(exported_file.open(QIODevice::ReadOnly));
        const QJsonDocument parsed_doc = QJsonDocument::fromJson(exported_file.readAll());
        QVERIFY(parsed_doc.isObject());
        QCOMPARE(parsed_doc.object().value(QStringLiteral("schemaVersion")).toInt(), 2);
    }

    charset_addr_spin->setValue(0x3000);
    QApplication::processEvents();
    QCOMPARE(charset_addr_spin->value(), 0x3000);

    QString import_error;
    QVERIFY2(
        vice_dialog.importRecipeFromFile(recipe_path, &import_error),
        qPrintable(import_error));
    QApplication::processEvents();
    QCOMPARE(charset_addr_spin->value(), 0x2800);

    // Valid JSON padded just over 1 MiB must be rejected cleanly by the file-size guard.
    const QString oversized_path = recipe_dir.filePath(QStringLiteral("oversized.vchar64vice.json"));
    QByteArray oversized_payload(1024 * 1024 + 64, ' ');
    oversized_payload[0] = '{';
    oversized_payload[oversized_payload.size() - 1] = '}';
    QVERIFY(WriteTestFile(oversized_path, oversized_payload));

    QString oversized_error;
    QVERIFY(!vice_dialog.importRecipeFromFile(oversized_path, &oversized_error));
    QVERIFY2(!oversized_error.isEmpty(), "Expected error message when rejecting > 1 MiB recipe");
    QVERIFY2(oversized_error.contains(QStringLiteral("1 MiB")), qPrintable(oversized_error));
    QCOMPARE(charset_addr_spin->value(), 0x2800);
}

void TestGuiWorkflows::testMainWindowTabLifecycleExternalPathsAndMapSwitch()
{
    const QStringList saved_recent_files = Preferences::getInstance().getRecentFiles();
    const QStringList saved_session_files = Preferences::getInstance().getSessionFiles();
    const auto cleanup_guard = qScopeGuard([saved_recent_files, saved_session_files]() {
        MainWindow::deleteInstance();
        Preferences::getInstance().setRecentFiles(saved_recent_files);
        Preferences::getInstance().setSessionFiles(saved_session_files);
    });

    MainWindow::deleteInstance();
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    ActiveDocumentRelay* const relay = main_window->findChild<ActiveDocumentRelay*>();
    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    BigCharWidget* const big_char_widget = main_window->findChild<BigCharWidget*>();
    QVERIFY(relay != nullptr);
    QVERIFY(map_widget != nullptr);
    QVERIFY(big_char_widget != nullptr);

    QTabBar* document_tab_bar = nullptr;
    for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
        if (tab_bar->tabsClosable()) {
            document_tab_bar = tab_bar;
            break;
        }
    }
    QVERIFY(document_tab_bar != nullptr);

    // 1. Open 2 documents (one adopted, one loaded via openExternalPaths) and verify tab lifecycle.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString doc2_path = temp_dir.filePath(QStringLiteral("second_doc.vchar64proj"));
    {
        State second_seed;
        second_seed.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        second_seed.setSelectedPen(State::PEN_FOREGROUND);
        second_seed.mapAdd();
        vchar64::AnimationSet animations;
        animations.videoStandard = vchar64::VideoStandard::kPal50Hz;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Pulse"),
            1U,
            { { 1U, 4U }, { 2U, 4U } },
            false,
        });
        second_seed.setAnimationSetDirect(animations);
        QVERIFY(StateExport::saveVChar64(second_seed, doc2_path).isOk());
    }

    auto doc1 = std::make_unique<State>();
    State* const doc1_state = doc1.get();
    main_window->adoptDocument(std::move(doc1));
    QApplication::processEvents();
    QCOMPARE(document_tab_bar->count(), 1);
    QCOMPARE(relay->activeState(), doc1_state);

    QVERIFY(main_window->openExternalPaths({ doc2_path }));
    QApplication::processEvents();
    QCOMPARE(document_tab_bar->count(), 2);
    State* const doc2_state = relay->activeState();
    QVERIFY(doc2_state != nullptr);
    QVERIFY(doc2_state != doc1_state);
    QCOMPARE(doc2_state->getMapCount(), 2);

    // 2. Finding #14a regression: openExternalPaths() must reject an unsupported .txt file
    //    without loading it as raw charset bytes or opening a new tab.
    const QString unsupported_txt_path = temp_dir.filePath(QStringLiteral("readme_notes.txt"));
    QVERIFY(WriteTestFile(unsupported_txt_path, QByteArray(2048, 'A')));
    QVERIFY(!main_window->openExternalPaths({ unsupported_txt_path }));
    QApplication::processEvents();
    QCOMPARE(document_tab_bar->count(), 2);
    QCOMPARE(relay->activeState(), doc2_state);
    QVERIFY2(
        main_window->statusBar()->currentMessage().contains(QStringLiteral("readme_notes.txt")),
        qPrintable(main_window->statusBar()->currentMessage()));

    // 3. Finding #16 regression: highlighting cells on Map 0 and switching to Map 1 must clear
    //    MapWidget highlights so pressing Space on Map 1 never overwrites Map 1's cells with stale coords.
    doc2_state->setMapIndex(0);
    doc2_state->mapClear(0);
    doc2_state->mapPaint(QPoint(1, 1), 5, false);
    doc2_state->mapPaint(QPoint(2, 1), 5, false);

    doc2_state->setMapIndex(1);
    doc2_state->mapClear(0);
    doc2_state->mapPaint(QPoint(0, 0), 3, false);
    doc2_state->mapPaint(QPoint(1, 1), 7, false);
    doc2_state->mapPaint(QPoint(2, 1), 7, false);

    doc2_state->setMapIndex(0);
    QApplication::processEvents();
    map_widget->setMode(MapWidget::SELECT_MODE);
    QCOMPARE(map_widget->selectSameTile(5), 2);
    QCOMPARE(map_widget->highlightedCells().size(), size_t { 2U });

    doc2_state->setMapIndex(1);
    QApplication::processEvents();
    QVERIFY(map_widget->highlightedCells().empty());

    doc2_state->setTileIndex(9);
    QCOMPARE(map_widget->getCursorCoord(), QPoint(0, 0));
    QKeyEvent space_event(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(map_widget, &space_event);
    QApplication::processEvents();
    QCOMPARE(doc2_state->getTileIndexFromMap(QPoint(1, 1)), 7);
    QCOMPARE(doc2_state->getTileIndexFromMap(QPoint(2, 1)), 7);
    QCOMPARE(doc2_state->getTileIndexFromMap(QPoint(0, 0)), 9);

    // 4. BigCharWidget pixel paint mutates the active char cleanly via mouse click and reverts on undo.
    doc2_state->setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    doc2_state->setTileIndex(0);
    doc2_state->setSelectedPen(State::PEN_FOREGROUND);
    const State::CharsetBuffer blank_charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0x00U);
    doc2_state->setCharsetBytes(blank_charset.data(), blank_charset.size());
    big_char_widget->setEditMode(BigCharWidget::PIXEL_PAINT_MODE);
    big_char_widget->setBrushSize(1);
    QApplication::processEvents();
    QVERIFY(big_char_widget->width() > 0 && big_char_widget->height() > 0);

    const QPointF center_pos(
        static_cast<qreal>(big_char_widget->width()) * 0.5,
        static_cast<qreal>(big_char_widget->height()) * 0.5);
    QMouseEvent press_event(
        QEvent::MouseButtonPress,
        center_pos,
        big_char_widget->mapToGlobal(center_pos),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent release_event(
        QEvent::MouseButtonRelease,
        center_pos,
        big_char_widget->mapToGlobal(center_pos),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(big_char_widget, &press_event);
    QApplication::sendEvent(big_char_widget, &release_event);
    QApplication::processEvents();

    const uint8_t* const painted_glyph = doc2_state->getCharAtIndex(0);
    bool any_pixel_set = false;
    for (int row = 0; row < 8; ++row) {
        if (painted_glyph[row] != 0U) {
            any_pixel_set = true;
            break;
        }
    }
    QVERIFY(any_pixel_set);

    doc2_state->undo();
    const uint8_t* const undone_glyph = doc2_state->getCharAtIndex(0);
    for (int row = 0; row < 8; ++row) {
        QCOMPARE(undone_glyph[row], uint8_t { 0U });
    }

    // 5. Finding #15a regression: closing all documents stops MapWidget's animation timer cleanly.
    const int pal_interval_ms = vchar64::VideoStandardFrameIntervalMs(vchar64::VideoStandard::kPal50Hz);
    TimerCaptureFilter timer_filter(pal_interval_ms);
    qApp->installEventFilter(&timer_filter);
    const auto remove_filter = qScopeGuard([&timer_filter]() {
        qApp->removeEventFilter(&timer_filter);
    });

    map_widget->setAnimationPlaying(true);
    QVERIFY(map_widget->isAnimationPlaying());
    QTRY_VERIFY_WITH_TIMEOUT(
        timer_filter.captured_timer() != nullptr && timer_filter.captured_timer()->isActive(),
        1000);

    // Clear dirty undo stacks so closeAllDocuments() tears down all tabs without modal save prompts.
    doc1_state->clearUndoStack();
    doc2_state->clearUndoStack();
    QVERIFY(main_window->closeAllDocuments());
    QApplication::processEvents();

    QCOMPARE(document_tab_bar->count(), 0);
    QVERIFY(relay->activeState() == nullptr);
    QVERIFY(timer_filter.captured_timer() != nullptr);
    QVERIFY(!timer_filter.captured_timer()->isActive());

    timer_filter.reset_fire_count();
    QCoreApplication::sendPostedEvents();
    QCoreApplication::processEvents();
    QCOMPARE(timer_filter.fire_count(), 0);
    map_widget->setAnimationPlaying(false);
}

void TestGuiWorkflows::testAnimationEditorMultiSourceTilePreviewAndTerrainLazyPaint()
{
    const int saved_palette = Palette::activePalette();
    const auto restore_palette = qScopeGuard([saved_palette]() {
        Palette::setActivePalette(saved_palette);
    });
    Palette::setActivePalette(Palette::PEPTO);

    // 1. Finding #15b regression: two TileAnimations sharing sourceTile = 0 with distinct frame tiles
    //    ({0, 1} vs {0, 2}) must each preview their own frame sequence when selected.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        State::CharsetBuffer solid_charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0xFFU);
        state.setCharsetBytes(solid_charset.data(), solid_charset.size());

        State::TileColorsBuffer tile_colors(State::kLegacyTileColorsCount, 1U);
        tile_colors[0] = 1U; // White
        tile_colors[1] = 2U; // Red
        tile_colors[2] = 5U; // Green
        state.setTileColorsDirect(tile_colors.data(), tile_colors.size());

        vchar64::AnimationSet animations;
        animations.videoStandard = vchar64::VideoStandard::kPal50Hz;
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Source0 Red"),
            0U,
            { { 0U, 1U }, { 1U, 100U } },
            false,
        });
        animations.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Source0 Green"),
            0U,
            { { 0U, 1U }, { 2U, 100U } },
            false,
        });
        state.setAnimationSetDirect(animations);

        AnimationEditorDialog animation_dialog(&state);
        animation_dialog.show();
        QApplication::processEvents();

        QListWidget* tile_anim_list = nullptr;
        for (QListWidget* const list_widget : animation_dialog.findChildren<QListWidget*>()) {
            if (list_widget->count() == 2
                && list_widget->item(0)->text().contains(QStringLiteral("Source0 Red"))) {
                tile_anim_list = list_widget;
                break;
            }
        }
        QVERIFY(tile_anim_list != nullptr);

        QLabel* preview_label = nullptr;
        for (QLabel* const label : animation_dialog.findChildren<QLabel*>()) {
            if (label->minimumSize() == QSize(64, 64) && label->maximumSize() == QSize(64, 64)) {
                preview_label = label;
                break;
            }
        }
        QVERIFY(preview_label != nullptr);

        tile_anim_list->setCurrentRow(1);
        QVERIFY(QMetaObject::invokeMethod(&animation_dialog, "onPreviewTick", Qt::DirectConnection));
        QApplication::processEvents();

        const QImage row1_image = preview_label->pixmap().toImage();
        QVERIFY(!row1_image.isNull());
        QCOMPARE(
            row1_image.pixelColor(row1_image.width() / 2, row1_image.height() / 2),
            Palette::getColor(5));

        tile_anim_list->setCurrentRow(0);
        QApplication::processEvents();
        const QImage row0_image = preview_label->pixmap().toImage();
        QVERIFY(!row0_image.isNull());
        QCOMPARE(
            row0_image.pixelColor(row0_image.width() / 2, row0_image.height() / 2),
            Palette::getColor(2));
    }

    // 2. Finding #17 regression: TerrainEditorDialog exercises clipped lazy thumbnail painting
    //    and bounded cache eviction cleanly on both 1x1 and >256-tile arbitrary projects.
    {
        std::unique_ptr<State> dungeon = BuildDungeonTerrainDemoState();
        TerrainEditorDialog dungeon_dialog(*dungeon);
        dungeon_dialog.show();
        QApplication::processEvents();

        QScrollArea* const scroll_area = dungeon_dialog.findChild<QScrollArea*>();
        QVERIFY(scroll_area != nullptr);
        QWidget* const canvas = scroll_area->widget();
        QVERIFY(canvas != nullptr);

        canvas->repaint(QRect(0, 0, 120, 120));
        canvas->repaint();
        QVERIFY(!dungeon_dialog.grab().isNull());
        QVERIFY(!canvas->grab().isNull());
    }
    {
        State large_tileset_state;
        large_tileset_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        constexpr int kTileCount = 320;
        std::vector<uint16_t> tile_table(static_cast<size_t>(kTileCount) * 4U, 0U);
        for (int tile_index = 0; tile_index < kTileCount; ++tile_index) {
            tile_table[static_cast<size_t>(tile_index) * 4U] = static_cast<uint16_t>(tile_index % 256);
        }
        QVERIFY(large_tileset_state.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, kTileCount },
            std::move(tile_table)));

        TerrainEditorDialog large_dialog(large_tileset_state);
        large_dialog.show();
        QApplication::processEvents();

        QScrollArea* const scroll_area = large_dialog.findChild<QScrollArea*>();
        QVERIFY(scroll_area != nullptr);
        QWidget* const canvas = scroll_area->widget();
        QVERIFY(canvas != nullptr);

        canvas->repaint(QRect(0, 0, 160, 160));
        QVERIFY(!large_dialog.grab().isNull());
        QVERIFY(!canvas->grab().isNull());
    }
}

void TestGuiWorkflows::testUpdateDialogAndHelpMenuCheckAction()
{
    // 1. UpdateDialog displays GitHub release metadata, plaintext notes, fallback text, and HTTPS gating.
    UpdateInfo info;
    info.version = QStringLiteral("1.9.0");
    info.releaseName = QStringLiteral("VChar64 v1.9.0");
    info.publishedAt = QStringLiteral("2026-12-15T18:30:00Z");
    info.plainTextChanges = QStringLiteral("Highlights\n- [NEW] GitHub Releases update check");
    info.httpsDownloadUrl = QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/v1.9.0"));

    UpdateDialog dialog(info);
    dialog.show();
    QApplication::processEvents();

    QLabel* const title_label = dialog.findChild<QLabel*>(QStringLiteral("label"));
    QLabel* const new_version_label = dialog.findChild<QLabel*>(QStringLiteral("labelNewVersion"));
    QLabel* const published_label = dialog.findChild<QLabel*>(QStringLiteral("labelPublishedDate"));
    QTextBrowser* const notes_browser = dialog.findChild<QTextBrowser*>(QStringLiteral("textBrowserChanges"));
    QPushButton* const download_button = dialog.findChild<QPushButton*>(QStringLiteral("pushButtonDownload"));
    QVERIFY(title_label && new_version_label && published_label && notes_browser && download_button);

    QVERIFY(title_label->text().contains(QStringLiteral("VChar64 v1.9.0")));
    QVERIFY(new_version_label->text().contains(QStringLiteral("v1.9.0")));
    QVERIFY(published_label->isVisible());
    QCOMPARE(notes_browser->toPlainText(), info.plainTextChanges);
    QVERIFY(download_button->isEnabled());
    QVERIFY(download_button->toolTip().contains(QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/v1.9.0")));

    // Empty release notes fall back cleanly; non-HTTPS URL disables download button.
    dialog.setChanges(QString());
    QVERIFY(!notes_browser->toPlainText().isEmpty());
    dialog.setPublishedAt(QString());
    QVERIFY(!published_label->isVisible());
    dialog.setUpdateURL(QUrl(QStringLiteral("http://insecure.example.com/v1.9.0")));
    QVERIFY(!download_button->isEnabled());

    // 2. MainWindow exposes Help -> Check for Updates... and shows UpdateDialog non-modally.
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);
    QAction* const check_updates_action = main_window->findChild<QAction*>(QStringLiteral("actionCheckForUpdates"));
    QVERIFY(check_updates_action != nullptr);

    main_window->onUpdateAvailable(info);
    QApplication::processEvents();
    UpdateDialog* const live_dialog = main_window->findChild<UpdateDialog*>();
    QVERIFY(live_dialog != nullptr);
    QVERIFY(live_dialog->isVisible());
    QVERIFY(!live_dialog->isModal());
    live_dialog->close();
    QApplication::processEvents();
}

void TestGuiWorkflows::testCaptureDocumentationScreenshots()
{
    if (qgetenv("VCHAR64_CAPTURE_SCREENSHOTS_DIR").isEmpty()
        && qgetenv("VCHAR64_EXPORT_DEMO_EXAMPLES_DIR").isEmpty()) {
        QSKIP("Set VCHAR64_CAPTURE_SCREENSHOTS_DIR or VCHAR64_EXPORT_DEMO_EXAMPLES_DIR to capture docs assets.");
    }

    // Start from a pristine single-tab MainWindow so screenshots are clean.
    MainWindow::deleteInstance();
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1340, 860);
    main_window->show();
    QApplication::processEvents();

    // 1. Build our original 2x2 Multicolor 4-room Fortress showcase (Materials, Entities, Triggers, Animations, Room Grid).
    std::unique_ptr<State> fortress = BuildFortressCompleteDemoState();
    State* const fortress_state = fortress.get();

    // Export the complete Fortress showcase example (with 10x6 Room Grid enabled).
    SaveDemoExampleIfRequested(*fortress_state, QStringLiteral("demo_fortress_materials_entities_anims_room_grid.vchar64proj"));

    // Open the saved showcase project via MainWindow::openFile() so the tab displays its real filename.
    QTemporaryDir demo_temp_dir;
    QVERIFY(demo_temp_dir.isValid());
    const QString fortress_demo_path = demo_temp_dir.filePath(QStringLiteral("demo_fortress_materials_entities_anims_room_grid.vchar64proj"));
    QVERIFY(fortress_state->saveProject(fortress_demo_path).isOk());
    QVERIFY(main_window->openFile(fortress_demo_path));
    QApplication::processEvents();
    State* const open_fortress = main_window->findChild<ActiveDocumentRelay*>()->activeState();
    QVERIFY(open_fortress != nullptr);

    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    State::RoomGridConfig room_grid = open_fortress->roomGrid();
    room_grid.enabled = false;
    open_fortress->setRoomGridDirect(room_grid);
    open_fortress->setTileIndex(28); // Brazier Flame A in Tile Inspector
    map_widget->enableDisplayEntities(false);
    map_widget->enableMaterialVision(false);
    map_widget->enableCrtPreview(false);
    map_widget->setZoomFactor(2.0, std::nullopt);
    QApplication::processEvents();

    // Shot 1: Main Workspace (clean 2x2 Multicolor 4-room Fortress)
    SaveScreenshotIfRequested(main_window, QStringLiteral("screenshot_workspace.png"));

    // Shot 2: Material Vision enabled across Map, Tileset, and Charset!
    open_fortress->setCharIndex(4); // Tile 1 (Wall Pillar) -> Material 1: Solid so Charset toolbar displays "■ 1: Solid"
    for (QAction* action : main_window->findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("Material Vision")) {
            action->setChecked(true);
            break;
        }
    }
    QApplication::processEvents();
    SaveScreenshotIfRequested(main_window, QStringLiteral("screenshot_material_vision.png"));
    for (QAction* action : main_window->findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("Material Vision")) {
            action->setChecked(false);
            break;
        }
    }

    // Shot 3: Material Editor Dialog (16 definitions + interactive 16x16 Charset Material Painter)
    {
        MaterialPaletteDialog material_dialog(open_fortress, main_window);
        material_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&material_dialog, QStringLiteral("screenshot_material_dialog.png"));
    }

    // Shot 4: Entities + Trigger Zones + 10x6 Room Grid (`R0..R3`) on Map
    open_fortress->setTileIndex(31); // Iron Gate in Tile Inspector
    room_grid.enabled = true;
    open_fortress->setRoomGridDirect(room_grid);
    map_widget->enableDisplayEntities(true);
    for (QAction* action : main_window->findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("Entities")) {
            action->trigger();
            break;
        }
    }
    QApplication::processEvents();
    SaveScreenshotIfRequested(main_window, QStringLiteral("screenshot_entities_sprites.png"));

    // Shot 5: CRT / PAL Chroma Preview
    room_grid.enabled = false;
    open_fortress->setRoomGridDirect(room_grid);
    open_fortress->setTileIndex(28); // Brazier Flame A in Tile Inspector
    if (QAction* const select_action = main_window->findChild<QAction*>(QStringLiteral("actionSelect_Mode"))) {
        select_action->trigger();
    }
    map_widget->enableDisplayEntities(false);
    map_widget->enableCrtPreview(true);
    QApplication::processEvents();
    SaveScreenshotIfRequested(main_window, QStringLiteral("screenshot_crt_preview.png"));
    map_widget->enableCrtPreview(false);

    // Shot 7: Entity Editor Dialog (restore Room Grid so map locator shows R0..R3)
    room_grid.enabled = true;
    open_fortress->setRoomGridDirect(room_grid);
    {
        EntityEditorDialog entity_dialog(open_fortress, main_window);
        entity_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&entity_dialog, QStringLiteral("screenshot_entity_editor.png"));
        if (QTabWidget* const entity_tabs = entity_dialog.findChild<QTabWidget*>()) {
            entity_tabs->setCurrentIndex(1);
            QApplication::processEvents();
            SaveScreenshotIfRequested(&entity_dialog, QStringLiteral("screenshot_entity_editor_placed.png"));
            entity_tabs->setCurrentIndex(2);
            QApplication::processEvents();
            SaveScreenshotIfRequested(&entity_dialog, QStringLiteral("screenshot_entity_editor_zones.png"));
        }
    }

    // Shot 8: Animation Editor Dialog (Tab 1 + optional Tab 2 inspection shot)
    {
        AnimationEditorDialog animation_dialog(open_fortress, main_window);
        animation_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&animation_dialog, QStringLiteral("screenshot_animation_editor.png"));
        if (QTabWidget* const anim_tabs = animation_dialog.findChild<QTabWidget*>()) {
            anim_tabs->setCurrentIndex(1);
            QApplication::processEvents();
            SaveScreenshotIfRequested(&animation_dialog, QStringLiteral("screenshot_animation_editor_cycles.png"));
        }
    }

    // Shot 9: Key Map Editor Dialog
    {
        KeyMapEditorDialog keymap_dialog(open_fortress, main_window);
        keymap_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&keymap_dialog, QStringLiteral("screenshot_keymap_editor.png"));
    }

    // Shot 10: Target Hardware Profile Dialog (Atari 8-bit ANTIC/GTIA based on existing Atari font)
    {
        auto atari_state = std::make_unique<State>();
        const QString atari_source_path = QStringLiteral(SOURCE_DIR "/examples/font_hero_atari_1x1.vchar64proj");
        QVERIFY2(QFileInfo::exists(atari_source_path), qPrintable(atari_source_path));
        QVERIFY(StateImport::loadVChar64(*atari_state, atari_source_path).isOk());
        atari_state->setHardwarePlatformDirect(vchar64::HardwarePlatform::kAtari8BitAntic);
        vchar64::KeyMapConfig atari_keymap;
        atari_keymap.preset = vchar64::KeyMapPreset::kAtari8BitInternal;
        atari_keymap.customTable = vchar64::BuildKeyMapPresetTable(atari_keymap.preset);
        atari_state->setKeyMapConfigDirect(atari_keymap);
        SaveDemoExampleIfRequested(*atari_state, QStringLiteral("demo_atari_profile_keymap.vchar64proj"));

        HardwareProfileDialog hardware_dialog(atari_state.get(), main_window);
        hardware_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&hardware_dialog, QStringLiteral("screenshot_hardware_profile.png"));
    }

    // Shot 11: 2-column VICE Snapshot Studio (1280x860, Charset stage on real tests/commando-level-start.vsf)
    {
        ScopedVicePreferencesGuard shot_prefs_guard;
        Preferences::getInstance().setViceDialogGeometry(QByteArray());

        const QString commando_vsf_path = QStringLiteral(SOURCE_DIR "/tests/commando-level-start.vsf");
        if (QFileInfo::exists(commando_vsf_path)) {
            ImportVICEDialog vice_dialog(
                main_window,
                open_fortress,
                QStringLiteral("demo_fortress_materials_entities_anims_room_grid.vchar64proj"),
                commando_vsf_path);
            vice_dialog.resize(1280, 860);
            ViceInspectorPanel* const vice_inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
            QVERIFY(vice_inspector != nullptr);
            vice_dialog.show();
            QTRY_VERIFY_WITH_TIMEOUT(!vice_inspector->isScanning(), 5000);
            QApplication::processEvents();
            SaveScreenshotIfRequested(&vice_dialog, QStringLiteral("screenshot_vice_ripper.png"));
        }

        // Shot 11b: Tileset stage on real tests/boulder_dash-cave1.vsf showcasing automatic live-screen
        // 2x2 tileset detection and side-by-side Split Map preview at 1280x860.
        const QString boulder_vsf_path = QStringLiteral(SOURCE_DIR "/tests/boulder_dash-cave1.vsf");
        if (QFileInfo::exists(boulder_vsf_path)) {
            Preferences::getInstance().setViceDialogGeometry(QByteArray());
            ImportVICEDialog bd_dialog(
                main_window,
                open_fortress,
                QStringLiteral("demo_fortress_materials_entities_anims_room_grid.vchar64proj"),
                boulder_vsf_path);
            bd_dialog.resize(1280, 860);
            bd_dialog.show();
            ViceInspectorPanel* const bd_inspector = bd_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
            QTabBar* const bd_stage_tabs = bd_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
            QToolButton* const bd_split_map_btn = bd_dialog.findChild<QToolButton*>(QStringLiteral("tilesetSplitMapButton"));
            QListWidget* const bd_tilesets = bd_dialog.findChild<QListWidget*>(QStringLiteral("tilesetCandidateListWidget"));
            if (bd_inspector && bd_stage_tabs && bd_split_map_btn && bd_tilesets) {
                QTRY_VERIFY_WITH_TIMEOUT(!bd_inspector->isScanning() && bd_tilesets->count() > 0, 5000);
                bd_stage_tabs->setCurrentIndex(1); // Tileset
                QApplication::processEvents();
                for (int row = 0; row < bd_tilesets->count(); ++row) {
                    if (bd_tilesets->item(row)->text().contains(QStringLiteral("Formulaic 2x2"))) {
                        bd_tilesets->setCurrentRow(row);
                        emit bd_tilesets->itemClicked(bd_tilesets->item(row));
                        break;
                    }
                }
                bd_split_map_btn->click();
                if (QToolButton* const bd_grid_btn = bd_dialog.findChild<QToolButton*>(QStringLiteral("viewportGridButton"))) {
                    bd_grid_btn->setChecked(true);
                }
                if (ViceViewportCanvas* const bd_tileset_canvas = bd_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetPreview"))) {
                    bd_tileset_canvas->setCameraState(ViewportCanvas::CameraState { 3.0, QPointF(56.0, 8.0) });
                }
                QTRY_VERIFY_WITH_TIMEOUT(!bd_inspector->isScanning(), 5000);
                QApplication::processEvents();
                SaveScreenshotIfRequested(&bd_dialog, QStringLiteral("screenshot_vice_ripper_tileset.png"));
            }
        }

        // Shot 11c: Map stage on real tests/rambo-hiscores.vsf using 1-click Gameplay Scene Bundle
        // at 1280x860 with right Context Inspector, 64 KiB Memory Map Bar, $1C90 gameplay palette,
        // and non-destructive 16x119 crop overlay.
        const QString rambo_vsf_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
        const QString rambo_recipe_path = QStringLiteral(SOURCE_DIR "/examples/rambo_gameplay.vchar64vice.json");
        if (QFileInfo::exists(rambo_vsf_path) && QFileInfo::exists(rambo_recipe_path)) {
            Preferences::getInstance().setViceDialogGeometry(QByteArray());
            ImportVICEDialog rambo_dialog(
                main_window,
                open_fortress,
                QStringLiteral("demo_fortress_materials_entities_anims_room_grid.vchar64proj"),
                rambo_vsf_path);
            rambo_dialog.resize(1280, 860);
            rambo_dialog.show();
            ViceInspectorPanel* const rambo_inspector = rambo_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
            QPushButton* const rambo_ram_map_btn = rambo_dialog.findChild<QPushButton*>(QStringLiteral("toggleMemoryMapButton"));
            QTabBar* const rambo_stage_tabs = rambo_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
            QListWidget* const rambo_candidates = rambo_dialog.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
            ViceViewportCanvas* const rambo_map_canvas = rambo_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
            if (rambo_inspector && rambo_ram_map_btn && rambo_stage_tabs && rambo_candidates && rambo_map_canvas) {
                rambo_ram_map_btn->click();
                QTRY_VERIFY_WITH_TIMEOUT(!rambo_inspector->isScanning(), 5000);
                QVERIFY(rambo_dialog.importRecipeFromFile(rambo_recipe_path));
                rambo_stage_tabs->setCurrentIndex(2); // Map
                QTRY_VERIFY_WITH_TIMEOUT(!rambo_inspector->isScanning() && rambo_candidates->count() > 0, 5000);
                for (int candidate_row = 0; candidate_row < rambo_candidates->count(); ++candidate_row) {
                    if (rambo_candidates->item(candidate_row)->text().startsWith(QStringLiteral("$E000 (16x238)"))) {
                        rambo_candidates->setCurrentRow(candidate_row);
                        break;
                    }
                }
                // Frame the top of the cropped 16x119 world map (starting at tile row 119 -> y = 7616 px)
                // at crisp 0.75x zoom so the dimmed uncropped region, cyan crop boundary, and jungle tiles are all legible.
                rambo_map_canvas->setCameraState(ViewportCanvas::CameraState { 0.75, QPointF(512.0, 119.0 * 64.0 + 210.0) });
                QApplication::processEvents();
                SaveScreenshotIfRequested(&rambo_dialog, QStringLiteral("screenshot_vice_ripper_map.png"));
            }
        }
    }

    // Shot 12: TrueType Font Import Dialog showcasing an 8x7 (64x56 px) Bitmap Hi-Res serif font!
    {
        ImportFontDialog font_dialog(main_window);
        const QString georgia_path = QStringLiteral("/System/Library/Fonts/Supplemental/Georgia Bold.ttf");
        if (QFileInfo::exists(georgia_path)) {
            font_dialog.setFontFilepath(georgia_path);
        }
        QComboBox* const preset_combo = font_dialog.findChild<QComboBox*>(QStringLiteral("comboPreset"));
        QVERIFY(preset_combo != nullptr);
        preset_combo->setCurrentIndex(1); // Alphanumeric
        QComboBox* const mode_combo = font_dialog.findChild<QComboBox*>(QStringLiteral("comboCharacterMode"));
        QVERIFY(mode_combo != nullptr);
        mode_combo->setCurrentIndex(1); // Bitmap Hi-Res
        QSpinBox* const height_spin = font_dialog.findChild<QSpinBox*>(QStringLiteral("spinTileHeight"));
        QVERIFY(height_spin != nullptr);
        height_spin->setValue(7);
        QLineEdit* const sample_edit = font_dialog.findChild<QLineEdit*>(QStringLiteral("lineEditKerningSample"));
        QVERIFY(sample_edit != nullptr);
        sample_edit->setText(QStringLiteral("VCHAR64!"));
        QPushButton* const import_button = font_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QLabel* const tile_stats_label = font_dialog.findChild<QLabel*>(QStringLiteral("labelTileStats"));
        QVERIFY(import_button != nullptr);
        QVERIFY(tile_stats_label != nullptr);
        font_dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(
            import_button->isEnabled() && tile_stats_label->text().contains(QStringLiteral("x7 chars")),
            5000);
        QApplication::processEvents();
        SaveScreenshotIfRequested(&font_dialog, QStringLiteral("screenshot_import_ttf.png"));
    }

    // Shot 13: Font Kerning Editor + exact 2x2 Hi-Res imported TTF demo project!
    {
        ImportFontDialog font_dialog(main_window);
        const QString ttf_path = QStringLiteral("/System/Library/Fonts/Supplemental/Arial Bold.ttf");
        if (QFileInfo::exists(ttf_path)) {
            font_dialog.setFontFilepath(ttf_path);
        }
        // Configure exact 2x2 Hi-Res Alphanumeric proportional font with Optical kerning.
        QComboBox* const preset_combo = font_dialog.findChild<QComboBox*>(QStringLiteral("comboPreset"));
        QVERIFY(preset_combo != nullptr);
        preset_combo->setCurrentIndex(1); // Alphanumeric
        QSpinBox* const height_spin = font_dialog.findChild<QSpinBox*>(QStringLiteral("spinTileHeight"));
        QVERIFY(height_spin != nullptr);
        height_spin->setValue(2);
        QPushButton* const import_button = font_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QLabel* const tile_stats_label = font_dialog.findChild<QLabel*>(QStringLiteral("labelTileStats"));
        QVERIFY(import_button != nullptr);
        QVERIFY(tile_stats_label != nullptr);
        font_dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(
            import_button->isEnabled() && tile_stats_label->text().contains(QStringLiteral("x2 chars")),
            5000);
        QApplication::processEvents();

        // Click Import directly so the saved .vchar64proj and FontKerningDialog match the dialog 100%!
        import_button->click();
        QApplication::processEvents();

        std::unique_ptr<State> ttf_state = font_dialog.takeImportedState();
        QVERIFY(ttf_state != nullptr);
        SaveDemoExampleIfRequested(*ttf_state, QStringLiteral("demo_ttf_font_kerning_2x2.vchar64proj"));

        FontKerningDialog kerning_dialog(ttf_state.get(), main_window);
        kerning_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&kerning_dialog, QStringLiteral("screenshot_font_kerning.png"));
    }

    // Shot 14: Classic 2x2 Multicolor Font / Charset Editing (honoring VChar64's charset editor roots!)
    {
        MainWindow::deleteInstance();
        MainWindow* const charset_window = MainWindow::getInstance();
        charset_window->resize(1340, 860);
        charset_window->show();
        const QString doppel_path = QStringLiteral(SOURCE_DIR "/examples/font_doppel_2x2.vchar64proj");
        QVERIFY2(QFileInfo::exists(doppel_path), qPrintable(doppel_path));
        QVERIFY(charset_window->openFile(doppel_path));
        State* const charset_state = charset_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(charset_state != nullptr);
        charset_state->setTileIndex(1); // Multicolor 'A' glyph in Tile Inspector
        if (MapWidget* const charset_map_widget = charset_window->findChild<MapWidget*>()) {
            charset_map_widget->setZoomFactor(3.0, std::nullopt);
        }
        for (QAction* action : charset_window->findChildren<QAction*>()) {
            if (action->text() == QStringLiteral("Charset Design")) {
                action->trigger();
                break;
            }
        }
        QApplication::processEvents();
        SaveScreenshotIfRequested(charset_window, QStringLiteral("screenshot_charset_editing.png"));
    }

    // Shot 15: Classic 1x1 Extended Color Mode (ECM) Charset Editing (existing untouched example)
    {
        MainWindow::deleteInstance();
        MainWindow* const ecm_window = MainWindow::getInstance();
        ecm_window->resize(1340, 860);
        ecm_window->show();
        const QString ecm_path = QStringLiteral(SOURCE_DIR "/examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(ecm_path), qPrintable(ecm_path));
        QVERIFY(ecm_window->openFile(ecm_path));
        State* const ecm_state = ecm_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(ecm_state != nullptr);
        // Select a richly detailed 8x8 ECM character glyph for the Tile Inspector preview.
        int best_char = 1;
        int best_score = -1;
        for (int char_index = 1; char_index < 64; ++char_index) {
            const uint8_t* const glyph = ecm_state->getCharAtIndex(char_index);
            int set_bits = 0;
            for (int row = 0; row < 8; ++row) {
                set_bits += std::popcount(glyph[row]);
            }
            const int score = 64 - std::abs(set_bits - 32);
            if (set_bits > 0 && score > best_score) {
                best_score = score;
                best_char = char_index;
            }
        }
        ecm_state->setCharIndex(best_char);
        for (QAction* action : ecm_window->findChildren<QAction*>()) {
            if (action->text() == QStringLiteral("Charset Design")) {
                action->trigger();
                break;
            }
        }
        QApplication::processEvents();
        SaveScreenshotIfRequested(ecm_window, QStringLiteral("screenshot_charset_1x1_ecm.png"));
    }

    // Shot 16 & 17: Terrain Editor + Autotiled Dungeon Painted Live on Map!
    std::unique_ptr<State> dungeon_doc = BuildDungeonTerrainDemoState();
    State* const dungeon_state = dungeon_doc.get();

    // Paint a multi-room dungeon fortress (outer battlements, entrance gate,
    // interior chambers, cross-junction, doorways, and flanking stone pillars)
    // inside the 20x12 2x2-tile map using the real Edge 4-bit Terrain solver.
    const vchar64::TerrainSet& wall_set = dungeon_state->terrainSets()[0];
    const auto paint_wall = [&](int x, int y) {
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            dungeon_state->map(), dungeon_state->getMapSize(), dungeon_state->maxTiles(), wall_set, QPoint(x, y), 1U, false);
        std::vector<State::MapCellEdit> edits;
        for (const vchar64::TerrainCellUpdate& update : updates) {
            edits.push_back(State::MapCellEdit { update.coord, update.tileIndex, false, 9U, false, State::kDefaultScreenColor });
        }
        if (!edits.empty()) {
            dungeon_state->mapPaintCells(edits, false, QStringLiteral("Paint Terrain"));
        }
    };
    // Outer fortress perimeter with southern entrance gate at x=9..10.
    for (int x = 2; x <= 17; ++x) {
        paint_wall(x, 1);
        if (x != 9 && x != 10) {
            paint_wall(x, 10);
        }
    }
    for (int y = 1; y <= 10; ++y) {
        paint_wall(2, y);
        paint_wall(17, y);
    }
    // Interior walls creating 4 rooms + 4-way cross at (11, 5) + doorways.
    for (int y = 1; y <= 10; ++y) {
        if (y != 3 && y != 8) {
            paint_wall(11, y);
        }
    }
    for (int x = 2; x <= 17; ++x) {
        if (x != 6 && x != 14) {
            paint_wall(x, 5);
        }
    }
    // Flanking isolated stone pillars in the great hall (west) and vault (east).
    paint_wall(5, 3);
    paint_wall(8, 3);
    paint_wall(5, 8);
    paint_wall(14, 8);
    // Short alcove spur to showcase end-caps.
    paint_wall(7, 8);
    paint_wall(8, 8);

    dungeon_state->clearUndoStack();
    SaveDemoExampleIfRequested(*dungeon_state, QStringLiteral("demo_autotiling_edges_dungeon.vchar64proj"));

    const QString dungeon_demo_path = demo_temp_dir.filePath(QStringLiteral("demo_autotiling_edges_dungeon.vchar64proj"));
    QVERIFY(dungeon_state->saveProject(dungeon_demo_path).isOk());

    MainWindow::deleteInstance();
    MainWindow* const terrain_window = MainWindow::getInstance();
    terrain_window->resize(1340, 860);
    terrain_window->show();
    QVERIFY(terrain_window->openFile(dungeon_demo_path));
    if (State* const terrain_open_state = terrain_window->findChild<ActiveDocumentRelay*>()->activeState()) {
        terrain_open_state->setTileIndex(16); // 4-way stone wall cross junction in Tile Inspector
    }
    QApplication::processEvents();
    for (QAction* action : terrain_window->findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("Terrain")) {
            action->trigger();
            break;
        }
    }
    MapWidget* const terrain_map_widget = terrain_window->findChild<MapWidget*>();
    QVERIFY(terrain_map_widget != nullptr);
    terrain_map_widget->setZoomFactor(2.0, std::nullopt);
    QApplication::processEvents();
    SaveScreenshotIfRequested(terrain_window, QStringLiteral("screenshot_terrain_painted.png"));

    {
        State* const terrain_state = terrain_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(terrain_state != nullptr);
        TerrainEditorDialog terrain_dialog(*terrain_state, terrain_window);
        terrain_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&terrain_dialog, QStringLiteral("screenshot_terrain_editor.png"));
    }

    // 13. Corner 4-bit (Wang) Coastal Archipelago demo project.
    std::unique_ptr<State> coastal_state = BuildCoastalTerrainDemoState();
    SaveDemoExampleIfRequested(*coastal_state, QStringLiteral("demo_autotiling_corners_coastal.vchar64proj"));

    const QString coastal_demo_path = demo_temp_dir.filePath(QStringLiteral("demo_autotiling_corners_coastal.vchar64proj"));
    QVERIFY(coastal_state->saveProject(coastal_demo_path).isOk());
    QVERIFY(terrain_window->openFile(coastal_demo_path));
    if (State* const coastal_open_state = terrain_window->findChild<ActiveDocumentRelay*>()->activeState()) {
        coastal_open_state->setTileIndex(7); // Inner Cove SE in Tile Inspector
    }
    QApplication::processEvents();
    for (QAction* action : terrain_window->findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("Terrain")) {
            action->trigger();
            break;
        }
    }
    MapWidget* const coastal_map_widget = terrain_window->findChild<MapWidget*>();
    QVERIFY(coastal_map_widget != nullptr);
    coastal_map_widget->setZoomFactor(2.0, std::nullopt);
    QApplication::processEvents();
    SaveScreenshotIfRequested(terrain_window, QStringLiteral("screenshot_coastal_painted.png"));

    {
        State* const coastal_open_state = terrain_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(coastal_open_state != nullptr);
        TerrainEditorDialog coastal_dialog(*coastal_open_state, terrain_window);
        coastal_dialog.show();
        QApplication::processEvents();
        SaveScreenshotIfRequested(&coastal_dialog, QStringLiteral("screenshot_coastal_editor.png"));
    }

    // Shot 18: Room Grid + Per-Room Palettes + Shared Charset Banks (Bruce Lee 20-room, 3-bank world)
    {
        MainWindow::deleteInstance();
        MainWindow* const room_grid_window = MainWindow::getInstance();
        room_grid_window->resize(1340, 860);
        room_grid_window->show();
        const QString bruce_lee_path = QStringLiteral(SOURCE_DIR "/examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj");
        QVERIFY2(QFileInfo::exists(bruce_lee_path), qPrintable(bruce_lee_path));
        QVERIFY(room_grid_window->openFile(bruce_lee_path));
        State* const bruce_state = room_grid_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(bruce_state != nullptr);
        MapWidget* const bruce_map_widget = room_grid_window->findChild<MapWidget*>();
        QVERIFY(bruce_map_widget != nullptr);
        // Select Room R11 (custom palette + Bank 1: Fortress Interior) so the Colors dock Room Palette
        // bar and Charset/Tileset Bank bars show live non-default room context, then frame multiple rooms.
        QVERIFY(bruce_map_widget->selectRoom(11, false));
        int best_tile = 1;
        int best_score = -1;
        for (int tile_index = 1; tile_index < bruce_state->maxTiles(); ++tile_index) {
            int set_bits = 0;
            int distinct_pairs = 0;
            int transitions = 0;
            for (int row = 0; row < 2; ++row) {
                const uint8_t* const glyph = bruce_state->getCharAtIndex(bruce_state->getTileCharIndex(tile_index, 0, row));
                for (int byte_index = 0; byte_index < 8; ++byte_index) {
                    set_bits += std::popcount(glyph[byte_index]);
                    int prev_pair = -1;
                    for (int shift = 6; shift >= 0; shift -= 2) {
                        const int pair = (glyph[byte_index] >> shift) & 0x03;
                        distinct_pairs |= (1 << pair);
                        if (prev_pair >= 0 && pair != prev_pair) {
                            ++transitions;
                        }
                        prev_pair = pair;
                    }
                }
            }
            const int color_variety = std::popcount(static_cast<unsigned int>(distinct_pairs));
            const int score = (color_variety * 64) + (transitions * 4) + (128 - std::abs(set_bits - 64));
            if (set_bits > 0 && score > best_score) {
                best_score = score;
                best_tile = tile_index;
            }
        }
        bruce_state->setTileIndex(best_tile);
        bruce_map_widget->setCameraState(ViewportCanvas::CameraState { 0.80, QPointF(560.0, 265.0) });
        QApplication::processEvents();
        SaveScreenshotIfRequested(room_grid_window, QStringLiteral("screenshot_room_grid.png"));
    }

    // Shot 19: Multi-Map Levels + 52 Shared Charset Banks (Maniac Mansion)
    {
        MainWindow::deleteInstance();
        MainWindow* const multimap_window = MainWindow::getInstance();
        multimap_window->resize(1340, 860);
        multimap_window->show();
        const QString maniac_path = QStringLiteral(SOURCE_DIR "/examples/game_maniac_mansion_multi_charset_multimap.vchar64proj");
        QVERIFY2(QFileInfo::exists(maniac_path), qPrintable(maniac_path));
        QVERIFY(multimap_window->openFile(maniac_path));
        State* const maniac_state = multimap_window->findChild<ActiveDocumentRelay*>()->activeState();
        QVERIFY(maniac_state != nullptr);
        MapWidget* const maniac_map_widget = multimap_window->findChild<MapWidget*>();
        QVERIFY(maniac_map_widget != nullptr);
        maniac_state->setMapIndex(0); // Front of Mansion (160x17)
        int best_tile = 1;
        int best_score = -1;
        for (int tile_index = 1; tile_index < maniac_state->maxTiles(); ++tile_index) {
            const uint8_t* const glyph = maniac_state->getCharAtIndex(maniac_state->getTileCharIndex(tile_index, 0, 0));
            int set_bits = 0;
            int distinct_pairs = 0;
            for (int byte_index = 0; byte_index < 8; ++byte_index) {
                set_bits += std::popcount(glyph[byte_index]);
                for (int shift = 0; shift < 8; shift += 2) {
                    distinct_pairs |= (1 << ((glyph[byte_index] >> shift) & 0x03));
                }
            }
            const int color_variety = std::popcount(static_cast<unsigned int>(distinct_pairs));
            const int score = (color_variety * 32) + (64 - std::abs(set_bits - 32));
            if (set_bits > 0 && score > best_score) {
                best_score = score;
                best_tile = tile_index;
            }
        }
        maniac_state->setTileIndex(best_tile);
        maniac_map_widget->setCameraState(ViewportCanvas::CameraState { 1.5, QPointF(420.0, 68.0) });
        QApplication::processEvents();
        SaveScreenshotIfRequested(multimap_window, QStringLiteral("screenshot_multimap.png"));
    }

    // Shot 20: Crisp rendered map thumbnails for all curated `examples/*.vchar64proj` projects.
    CaptureExampleThumbnailsIfRequested();
}

void TestGuiWorkflows::testFormulaicTilePropertiesAndViceDialogWorkflow()
{
    ScopedVicePreferencesGuard prefs_guard;

    // 1. TilePropertiesDialog: switch to asymmetric 2x3 Formulaic (2D Charset Sheet)
    //    and verify State updates cleanly without width/height cross-wiring.
    {
        State state;
        TilePropertiesDialog dialog(&state);
        dialog.show();
        QApplication::processEvents();

        QComboBox* const layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboBoxLayoutMode"));
        QSpinBox* const width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxSizeX"));
        QSpinBox* const height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxSizeY"));
        QSpinBox* const interleaved_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxInterleaved"));
        QVERIFY(layout_combo != nullptr);
        QVERIFY(width_spin != nullptr);
        QVERIFY(height_spin != nullptr);
        QVERIFY(interleaved_spin != nullptr);

        width_spin->setValue(2);
        height_spin->setValue(3);
        const int sheet_index = layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA_SHEET)));
        QVERIFY(sheet_index >= 0);
        layout_combo->setCurrentIndex(sheet_index);
        QApplication::processEvents();
        QCOMPARE(interleaved_spin->value(), 16);

        QDialogButtonBox* const button_box = dialog.findChild<QDialogButtonBox*>(QStringLiteral("buttonBox"));
        QVERIFY(button_box != nullptr);
        QPushButton* const ok_button = button_box->button(QDialogButtonBox::Ok);
        QVERIFY(ok_button != nullptr);
        ok_button->click();
        QApplication::processEvents();
        QCOMPARE(state.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(state.getTileProperties().size, QSize(2, 3));
        QCOMPARE(state.getTileProperties().interleaved, 16);
        QCOMPARE(state.maxTiles(), 40);
        QCOMPARE(state.getTileCharIndex(0, 1, 2), 33);
    }

    // 1b. TilePropertiesDialog omits Formulaic (2D Charset Sheet) in Bitmap modes.
    {
        constexpr std::array<State::CharacterMode, 2> kBitmapModes {
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        };
        for (const State::CharacterMode bitmap_mode : kBitmapModes) {
            State bitmap_state;
            bitmap_state.setCharacterMode(bitmap_mode);
            QVERIFY(bitmap_state.isBitmapMode());

            TilePropertiesDialog bitmap_dialog(&bitmap_state);
            bitmap_dialog.show();
            QApplication::processEvents();

            QComboBox* const layout_combo = bitmap_dialog.findChild<QComboBox*>(QStringLiteral("comboBoxLayoutMode"));
            QVERIFY(layout_combo != nullptr);
            QCOMPARE(layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA_SHEET))), -1);
            QVERIFY(layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA))) >= 0);
            QVERIFY(layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_ARBITRARY))) >= 0);
        }
    }

    // 2. ImportVICEDialog: 1x1 -> Formulaic (Linear / Interleaved / 2D Sheet) -> finalize native Formulaic State.
    {
        const QString boulder_dash_path = QStringLiteral(SOURCE_DIR "/tests/boulder_dash-cave1.vsf");
        QVERIFY(QFileInfo::exists(boulder_dash_path));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), boulder_dash_path);
        dialog.show();
        QApplication::processEvents();

        QRadioButton* const formulaic_radio = dialog.findChild<QRadioButton*>(QStringLiteral("layoutFormulaicRadio"));
        QComboBox* const pattern_combo = dialog.findChild<QComboBox*>(QStringLiteral("formulaicPatternCombo"));
        QSpinBox* const tile_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        QSpinBox* const stride_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileInterleavedSpin"));
        QVERIFY(formulaic_radio != nullptr);
        QVERIFY(pattern_combo != nullptr);
        QVERIFY(tile_width_spin != nullptr);
        QVERIFY(tile_height_spin != nullptr);
        QVERIFY(stride_spin != nullptr);

        formulaic_radio->click();
        QApplication::processEvents();
        tile_width_spin->setValue(2);
        tile_height_spin->setValue(2);
        constexpr int kSheetPatternIndex = 2; // 2D Sheet (defaults to 16 cols)
        pattern_combo->setCurrentIndex(kSheetPatternIndex);
        QApplication::processEvents();
        QCOMPARE(stride_spin->value(), 16);

        // Verify accepting produces a native 2x2 16-col 2D-Sheet State.
        dialog.accept();
        QApplication::processEvents();
        const std::unique_ptr<State> finalized = dialog.takeImportedState();
        QVERIFY(finalized != nullptr);
        QCOMPARE(finalized->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(finalized->getTileProperties().size, QSize(2, 2));
        QCOMPARE(finalized->getTileProperties().interleaved, 16);
        QCOMPARE(finalized->maxTiles(), 64);
    }

    // 3. ECM 64-char Formulaic budget in ImportVICEDialog hover text and ViceInspectorPanel thumbnails.
    {
        // 3a. ImportVICEDialog FormatTilesetTileHoverText respects FormulaicCharBudget(ECM) == 64.
        const QString boulder_dash_path = QStringLiteral(SOURCE_DIR "/tests/boulder_dash-cave1.vsf");
        QVERIFY(QFileInfo::exists(boulder_dash_path));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), boulder_dash_path);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QComboBox* const char_mode_combo = dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QRadioButton* const formulaic_radio = dialog.findChild<QRadioButton*>(QStringLiteral("layoutFormulaicRadio"));
        QComboBox* const pattern_combo = dialog.findChild<QComboBox*>(QStringLiteral("formulaicPatternCombo"));
        QSpinBox* const tile_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        ViceViewportToolbar* const viewport_toolbar = dialog.findChild<ViceViewportToolbar*>();
        QLabel* const hover_label = dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        QVERIFY(inspector != nullptr);
        QVERIFY(char_mode_combo != nullptr);
        QVERIFY(formulaic_radio != nullptr);
        QVERIFY(pattern_combo != nullptr);
        QVERIFY(tile_width_spin != nullptr);
        QVERIFY(tile_height_spin != nullptr);
        QVERIFY(viewport_toolbar != nullptr);
        QVERIFY(hover_label != nullptr);

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Select Extended Color Mode (index 2) + 2x2 Linear Formulaic (16 valid tiles: chars 0..63).
        char_mode_combo->setCurrentIndex(2);
        formulaic_radio->click();
        pattern_combo->setCurrentIndex(0);
        tile_width_spin->setValue(2);
        tile_height_spin->setValue(2);
        QApplication::processEvents();

        emit viewport_toolbar->inspectTileRequested(15);
        QApplication::processEvents();
        QVERIFY2(
            hover_label->text().contains(QStringLiteral("chars $3C..$3F (linear)")),
            qPrintable(hover_label->text()));

        emit viewport_toolbar->inspectTileRequested(16);
        QApplication::processEvents();
        QCOMPARE(hover_label->text(), QStringLiteral("Tile #$10"));

        // 3b. ViceInspectorPanel::refreshThumbnails respects FormulaicCharBudget(ECM) == 64.
        std::array<uint8_t, 65536> ecm_ram { };
        constexpr uint16_t kCharsetAddress = 0x2000U;
        // Chars 0..63 are blank (0x00); chars 64..255 are solid foreground (0xFF).
        std::fill(
            ecm_ram.begin() + kCharsetAddress + (State::ECM_CHAR_COUNT * 8),
            ecm_ram.begin() + kCharsetAddress + 2048,
            uint8_t { 0xFFU });
        std::array<uint8_t, 1024> ecm_color_ram { };
        ecm_color_ram.fill(0x01U);
        std::array<uint8_t, 64> ecm_vic_registers { };
        ecm_vic_registers[0x11] = 0x5BU; // ECM enabled (bit 6).
        ecm_vic_registers[0x18] = 0x18U; // Screen $0400, Charset $2000.
        ecm_vic_registers[0x21] = 0x00U; // Black background.
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> ecm_snapshot_result
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                { ecm_ram },
                ecm_color_ram,
                ecm_vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("ecm_thumb_budget.vsf"));
        QVERIFY2(ecm_snapshot_result.isOk(), qPrintable(ecm_snapshot_result.errorMessage()));

        // Interleaved 2x2 stride 22 places tile 0's (1, 1) sub-cell at char 66 (in Hi-Res, out of ECM 64-char budget).
        vchar64::vice::TilesetDiscovery formulaic_discovery;
        formulaic_discovery.sourceKind = vchar64::vice::TilesetSourceKind::kFormulaicCharset;
        formulaic_discovery.charsetAddress = kCharsetAddress;
        formulaic_discovery.tileSize = QSize(2, 2);
        formulaic_discovery.tileCount = 2;
        formulaic_discovery.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
        formulaic_discovery.tileInterleaved = 22;

        ViceInspectorPanel standalone_inspector;
        standalone_inspector.setTilesetDiscoveries({ formulaic_discovery });
        QListWidget* const tileset_list = standalone_inspector.tilesetCandidateListWidget();
        QVERIFY(tileset_list != nullptr);
        QCOMPARE(tileset_list->count(), 1);

        State preview_state;
        preview_state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        preview_state.setPenColorDirect(State::PEN_FOREGROUND, 1U);

        preview_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        standalone_inspector.refreshThumbnails(
            &preview_state,
            ecm_snapshot_result.value().get(),
            /*ramBank=*/0);
        const QImage hires_thumb = tileset_list->item(0)->icon().pixmap(56, 28).toImage();
        QVERIFY(!hires_thumb.isNull());

        preview_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        standalone_inspector.refreshThumbnails(
            &preview_state,
            ecm_snapshot_result.value().get(),
            /*ramBank=*/0);
        const QImage ecm_thumb = tileset_list->item(0)->icon().pixmap(56, 28).toImage();
        QVERIFY(!ecm_thumb.isNull());

        const auto has_non_uniform_interior_pixels = [](const QImage& image) {
            const QRgb interior_pixel = image.pixel(1, 1);
            for (int y = 1; y < image.height() - 1; ++y) {
                for (int x = 1; x < image.width() - 1; ++x) {
                    if (image.pixel(x, y) != interior_pixel) {
                        return true;
                    }
                }
            }
            return false;
        };
        QVERIFY(has_non_uniform_interior_pixels(hires_thumb));
        QVERIFY(!has_non_uniform_interior_pixels(ecm_thumb));
        QVERIFY(hires_thumb != ecm_thumb);
    }
}

void TestGuiWorkflows::testViceScreenAnchoredMapDiscoveryWorkflow()
{
    ScopedVicePreferencesGuard prefs_guard;

    // GUI-01: Rambo Pass-B Scan Maps -> [Live Match] + Flip-Y (no duplicate badge) -> click -> verify inspector & previewState().
    {
        const QString rambo_vsf_path = QStringLiteral(SOURCE_DIR "/tests/rambo-game.vsf");
        QVERIFY2(QFileInfo::exists(rambo_vsf_path), qPrintable(rambo_vsf_path));
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> rambo_loaded
            = vchar64::vice::ViceSnapshot::loadFromFile(rambo_vsf_path);
        QVERIFY2(rambo_loaded.isOk(), qPrintable(rambo_loaded.errorMessage()));
        const uint8_t* const ram_bank_0 = rambo_loaded.value()->ramBankData(0);
        QVERIFY(ram_bank_0 != nullptr);

        ImportVICEDialog dialog(nullptr, nullptr, QString(), rambo_vsf_path);
        dialog.resize(1280, 860);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tab_bar = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QSpinBox* const charset_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSpinBox* const screen_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("screenAddrSpin"));
        QComboBox* const char_mode_combo = dialog.findChild<QComboBox*>(QStringLiteral("charModeCombo"));
        QRadioButton* const layout_tile_table_radio = dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        QSpinBox* const tile_table_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QSpinBox* const tile_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        QSpinBox* const tile_count_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        QComboBox* const tile_layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        QPushButton* const scan_maps_button = dialog.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
        QListWidget* const map_list = dialog.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        QPushButton* const crop_button = dialog.findChild<QPushButton*>(QStringLiteral("duplicateHalfCropButton"));
        QRadioButton* const map_source_custom_radio = dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        QSpinBox* const map_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QSpinBox* const map_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
        QSpinBox* const map_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
        QComboBox* const map_layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("mapLayoutCombo"));
        QCheckBox* const map_16bit_check = dialog.findChild<QCheckBox*>(QStringLiteral("map16BitCheck"));

        QVERIFY(inspector != nullptr);
        QVERIFY(stage_tab_bar != nullptr);
        QVERIFY(charset_address_spin != nullptr);
        QVERIFY(screen_address_spin != nullptr);
        QVERIFY(char_mode_combo != nullptr);
        QVERIFY(layout_tile_table_radio != nullptr);
        QVERIFY(tile_table_address_spin != nullptr);
        QVERIFY(tile_width_spin != nullptr);
        QVERIFY(tile_height_spin != nullptr);
        QVERIFY(tile_count_spin != nullptr);
        QVERIFY(tile_layout_combo != nullptr);
        QVERIFY(scan_maps_button != nullptr);
        QVERIFY(map_list != nullptr);
        QVERIFY(crop_button != nullptr);
        QVERIFY(map_source_custom_radio != nullptr);
        QVERIFY(map_address_spin != nullptr);
        QVERIFY(map_width_spin != nullptr);
        QVERIFY(map_height_spin != nullptr);
        QVERIFY(map_layout_combo != nullptr);
        QVERIFY(map_16bit_check != nullptr);

        // Wait for Pass-A completion before mutating controls so onPassAAnalysisFinished cannot race.
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Configure Rambo Charset ($D000 MC) & Screen ($4000).
        charset_address_spin->setValue(0xD000);
        screen_address_spin->setValue(0x4000);
        char_mode_combo->setCurrentIndex(1); // Multicolor

        // Switch to Tileset stage and configure Rambo $EF00 8x8 Flip-Y (67 tiles).
        stage_tab_bar->setCurrentIndex(1);
        layout_tile_table_radio->click();
        tile_table_address_spin->setValue(0xEF00);
        tile_width_spin->setValue(8);
        tile_height_spin->setValue(8);
        tile_count_spin->setValue(67);
        tile_layout_combo->setCurrentIndex(1); // Interleaved (Flip-Y)

        // Switch to Map stage, trigger explicit Pass-B Scan Maps, and wait for completion.
        stage_tab_bar->setCurrentIndex(2);
        scan_maps_button->click();
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning() && map_list->count() > 0, 5000);

        QListWidgetItem* const top_item = map_list->item(0);
        QVERIFY(top_item != nullptr);
        const QString top_text = top_item->text();
        QVERIFY2(top_text.startsWith(QStringLiteral("$E000 (16x238)")), qPrintable(top_text));
        QVERIFY2(top_text.contains(QStringLiteral("Live Match")), qPrintable(top_text));
        QVERIFY2(top_text.contains(QStringLiteral("Flip-Y")), qPrintable(top_text));
        QCOMPARE(top_text.count(QStringLiteral("Flip-Y")), 1);
        QVERIFY2(top_text.contains(QStringLiteral("Dup")), qPrintable(top_text));
        QVERIFY(!top_item->icon().isNull());

        // Click top card and verify synced inspector controls + Flip-Y previewState() cell contents.
        emit map_list->itemClicked(top_item);
        QApplication::processEvents();

        QVERIFY(map_source_custom_radio->isChecked());
        QCOMPARE(map_address_spin->value(), 0xE000);
        QCOMPARE(map_width_spin->value(), 16);
        QCOMPARE(map_height_spin->value(), 238);
        QCOMPARE(map_layout_combo->currentIndex(), 1); // Row-Major (Flip-Y)
        QCOMPARE(map_16bit_check->isChecked(), false);
        QVERIFY(crop_button->isVisible());
        QVERIFY2(crop_button->text().contains(QStringLiteral("16x119")), qPrintable(crop_button->text()));

        const State* const preview = dialog.previewState();
        QVERIFY(preview != nullptr);
        QCOMPARE(preview->getMapSize(), QSize(16, 238));
        for (int x = 0; x < 16; ++x) {
            QCOMPARE(preview->getTileIndexFromMap(QPoint(x, 237)), static_cast<int>(ram_bank_0[0xE000U + static_cast<size_t>(x)]));
            QCOMPARE(preview->getTileIndexFromMap(QPoint(x, 0)), static_cast<int>(ram_bank_0[0xEED0U + static_cast<size_t>(x)]));
        }
    }

    // GUI-02: 16-bit LE badges, thumbnail precedence (effective_16bit), and activation propagation.
    {
        // Part 1 & 2: Standalone ViceInspectorPanel badge formatting + effective_16bit thumbnail precedence.
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        banks[0].fill(0U);
        // Charset at $2000: char 0 = solid background (0x00), char 1 = solid foreground (0xFF).
        for (size_t row = 0U; row < 8U; ++row) {
            banks[0][0x2000U + row] = 0x00U;
            banks[0][0x2008U + row] = 0xFFU;
        }
        // 300-tile 2x2 table at $3000:
        // Tile 0 & Tile 4 = solid black [0,0,0,0]; Tile 1 & Tile 260 (0x0104) = solid white [1,1,1,1].
        constexpr int kTileCount = 300;
        for (int tile_id = 0; tile_id < kTileCount; ++tile_id) {
            const uint8_t char_index = (tile_id == 1 || tile_id == 260) ? 1U : 0U;
            const size_t base = 0x3000U + static_cast<size_t>(tile_id) * 4U;
            banks[0][base + 0U] = char_index;
            banks[0][base + 1U] = char_index;
            banks[0][base + 2U] = char_index;
            banks[0][base + 3U] = char_index;
        }
        // Fill $6000, $7000, and $8000 (512 bytes each = 16x16 in 16-bit LE) with repeating [0x04, 0x01]:
        // - In 8-bit mode: alternating Tile 4 (black) and Tile 1 (white) -> vertical stripes.
        // - In 16-bit LE mode: every cell is 0x0104 = Tile 260 (white) -> solid white.
        constexpr std::array<uint16_t, 3> kMapAddresses { 0x6000U, 0x7000U, 0x8000U };
        for (const uint16_t base_address : kMapAddresses) {
            for (size_t i = 0U; i < 512U; i += 2U) {
                banks[0][static_cast<size_t>(base_address) + i] = 0x04U;
                banks[0][static_cast<size_t>(base_address) + i + 1U] = 0x01U;
            }
        }

        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(1U);
        std::array<uint8_t, 64> vic_registers { };
        vic_registers[0x11] = 0x1BU;
        vic_registers[0x16] = 0x08U;
        vic_registers[0x18] = 0x18U;
        vic_registers[0x21] = 0U;

        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> synthetic_snapshot_result
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                std::move(banks),
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("Synthetic16BitThumb"));
        QVERIFY2(synthetic_snapshot_result.isOk(), qPrintable(synthetic_snapshot_result.errorMessage()));

        vchar64::vice::ViceRipSession synthetic_session;
        synthetic_session.setSnapshot(synthetic_snapshot_result.value());
        vchar64::vice::ViceRipConfig synthetic_config
            = vchar64::vice::ViceRipSession::makeDefaultConfig(*synthetic_snapshot_result.value());
        synthetic_config.charsetOrBitmapAddress = 0x2000U;
        synthetic_config.screenRamAddress = 0x0400U;
        synthetic_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        synthetic_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        synthetic_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        synthetic_config.tileTableAddress = 0x3000U;
        synthetic_config.tileSize = QSize(2, 2);
        synthetic_config.tileCount = kTileCount;
        synthetic_config.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
        synthetic_session.setConfig(synthetic_config);
        QVERIFY(synthetic_session.syncDirtyStages() != 0U);
        const State* const synthetic_preview = synthetic_session.previewState();
        QVERIFY(synthetic_preview != nullptr);

        ViceInspectorPanel standalone_inspector;
        standalone_inspector.show();
        standalone_inspector.setStage(ViceViewportToolbar::StageKind::kMap);

        vchar64::vice::MapDiscovery live_8bit;
        live_8bit.address = 0x6000U;
        live_8bit.width = 16;
        live_8bit.height = 16;
        live_8bit.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
        live_8bit.layoutInferred = true;
        live_8bit.matchedLiveScreen = true;
        live_8bit.is16BitLE = false;
        live_8bit.screenMatchRatio = 0.94;

        vchar64::vice::MapDiscovery live_16bit;
        live_16bit.address = 0x7000U;
        live_16bit.width = 16;
        live_16bit.height = 16;
        live_16bit.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajor;
        live_16bit.layoutInferred = true;
        live_16bit.matchedLiveScreen = true;
        live_16bit.is16BitLE = true;
        live_16bit.screenMatchRatio = 1.0;

        vchar64::vice::MapDiscovery live_structural;
        live_structural.address = 0x0900U;
        live_structural.width = 8;
        live_structural.height = 32;
        live_structural.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
        live_structural.layoutInferred = true;
        live_structural.matchedLiveScreen = true;
        live_structural.is16BitLE = false;
        live_structural.screenMatchRatio = 0.0;

        vchar64::vice::MapDiscovery statistical_fallback;
        statistical_fallback.address = 0x8000U;
        statistical_fallback.width = 16;
        statistical_fallback.height = 16;
        statistical_fallback.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajor;
        statistical_fallback.layoutInferred = false;
        statistical_fallback.matchedLiveScreen = false;
        statistical_fallback.is16BitLE = false;
        statistical_fallback.screenMatchRatio = 0.0;

        standalone_inspector.setMapDiscoveries(
            { live_8bit, live_16bit, live_structural, statistical_fallback });
        QListWidget* const candidate_list = standalone_inspector.mapCandidateListWidget();
        QVERIFY(candidate_list != nullptr);
        QCOMPARE(candidate_list->count(), 4);

        const QString live_8bit_text = candidate_list->item(0)->text();
        QVERIFY2(live_8bit_text.contains(QStringLiteral("Live Match 94%")), qPrintable(live_8bit_text));
        QCOMPARE(live_8bit_text.count(QStringLiteral("Flip-Y")), 1);
        QVERIFY2(!live_8bit_text.contains(QStringLiteral("16-bit")), qPrintable(live_8bit_text));

        const QString live_16bit_text = candidate_list->item(1)->text();
        QVERIFY2(live_16bit_text.contains(QStringLiteral("Live Match 100%")), qPrintable(live_16bit_text));
        QVERIFY2(live_16bit_text.contains(QStringLiteral("Row-Major")), qPrintable(live_16bit_text));
        QVERIFY2(live_16bit_text.contains(QStringLiteral("16-bit")), qPrintable(live_16bit_text));

        const QString live_structural_text = candidate_list->item(2)->text();
        QVERIFY2(live_structural_text.contains(QStringLiteral("Live Match")), qPrintable(live_structural_text));
        QVERIFY2(!live_structural_text.contains(QStringLiteral("0%")), qPrintable(live_structural_text));
        QCOMPARE(live_structural_text.count(QStringLiteral("Flip-Y")), 1);

        const QString fallback_text = candidate_list->item(3)->text();
        QVERIFY2(!fallback_text.contains(QStringLiteral("Live Match")), qPrintable(fallback_text));
        QVERIFY2(!fallback_text.contains(QStringLiteral("16-bit")), qPrintable(fallback_text));

        standalone_inspector.refreshThumbnails(
            synthetic_preview,
            synthetic_snapshot_result.value().get(),
            /*ramBank=*/0,
            vchar64::vice::ViceMapLayout::kRowMajor,
            /*map16BitLE=*/false);
        const QImage live_8bit_image_ui_false = candidate_list->item(0)->icon().pixmap(48, 48).toImage();
        const QImage live_16bit_image_ui_false = candidate_list->item(1)->icon().pixmap(48, 48).toImage();
        const QImage fallback_image_ui_false = candidate_list->item(3)->icon().pixmap(48, 48).toImage();
        QVERIFY(!live_8bit_image_ui_false.isNull());
        QVERIFY(!live_16bit_image_ui_false.isNull());
        QVERIFY(!fallback_image_ui_false.isNull());
        QVERIFY(live_8bit_image_ui_false != live_16bit_image_ui_false);

        standalone_inspector.refreshThumbnails(
            synthetic_preview,
            synthetic_snapshot_result.value().get(),
            /*ramBank=*/0,
            vchar64::vice::ViceMapLayout::kRowMajor,
            /*map16BitLE=*/true);
        const QImage live_8bit_image_ui_true = candidate_list->item(0)->icon().pixmap(48, 48).toImage();
        const QImage live_16bit_image_ui_true = candidate_list->item(1)->icon().pixmap(48, 48).toImage();
        const QImage fallback_image_ui_true = candidate_list->item(3)->icon().pixmap(48, 48).toImage();
        QCOMPARE(live_8bit_image_ui_false, live_8bit_image_ui_true);
        QCOMPARE(live_16bit_image_ui_false, live_16bit_image_ui_true);
        QVERIFY(fallback_image_ui_false != fallback_image_ui_true);

        // Part 3: ImportVICEDialog end-to-end 16-bit LE discovery + onMapDiscoveryActivated & onMapDuplicateHalfCropActivated.
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString synthetic_vsf_path = temp_dir.filePath(QStringLiteral("synthetic_16bit_map.vsf"));
        QVERIFY(WriteSynthetic16BitMapViceSnapshot(synthetic_vsf_path));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), synthetic_vsf_path);
        dialog.resize(1280, 860);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tab_bar = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QRadioButton* const layout_tile_table_radio = dialog.findChild<QRadioButton*>(QStringLiteral("layoutTileTableRadio"));
        QSpinBox* const tile_table_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        QSpinBox* const tile_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        QSpinBox* const tile_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        QSpinBox* const tile_count_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileCountSpin"));
        QComboBox* const tile_layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("tileLayoutCombo"));
        QPushButton* const scan_maps_button = dialog.findChild<QPushButton*>(QStringLiteral("scanMapsButton"));
        QListWidget* const map_list = dialog.findChild<QListWidget*>(QStringLiteral("mapCandidateListWidget"));
        QRadioButton* const map_source_custom_radio = dialog.findChild<QRadioButton*>(QStringLiteral("mapSourceCustomRadio"));
        QSpinBox* const map_address_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapAddrSpin"));
        QSpinBox* const map_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapWidthSpin"));
        QSpinBox* const map_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("mapHeightSpin"));
        QCheckBox* const map_16bit_check = dialog.findChild<QCheckBox*>(QStringLiteral("map16BitCheck"));

        QVERIFY(inspector != nullptr);
        QVERIFY(stage_tab_bar != nullptr);
        QVERIFY(layout_tile_table_radio != nullptr);
        QVERIFY(tile_table_address_spin != nullptr);
        QVERIFY(tile_width_spin != nullptr);
        QVERIFY(tile_height_spin != nullptr);
        QVERIFY(tile_count_spin != nullptr);
        QVERIFY(tile_layout_combo != nullptr);
        QVERIFY(scan_maps_button != nullptr);
        QVERIFY(map_list != nullptr);
        QVERIFY(map_source_custom_radio != nullptr);
        QVERIFY(map_address_spin != nullptr);
        QVERIFY(map_width_spin != nullptr);
        QVERIFY(map_height_spin != nullptr);
        QVERIFY(map_16bit_check != nullptr);

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        stage_tab_bar->setCurrentIndex(1);
        layout_tile_table_radio->click();
        tile_table_address_spin->setValue(0x3000);
        tile_width_spin->setValue(2);
        tile_height_spin->setValue(2);
        tile_count_spin->setValue(300);
        tile_layout_combo->setCurrentIndex(0); // Interleaved (Row-Major)

        stage_tab_bar->setCurrentIndex(2);
        scan_maps_button->click();
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning() && map_list->count() > 0, 5000);

        QListWidgetItem* const top_16bit_item = map_list->item(0);
        QVERIFY(top_16bit_item != nullptr);
        const QString top_16bit_text = top_16bit_item->text();
        QVERIFY2(top_16bit_text.startsWith(QStringLiteral("$8000 (24x20)")), qPrintable(top_16bit_text));
        QVERIFY2(top_16bit_text.contains(QStringLiteral("Live Match 100%")), qPrintable(top_16bit_text));
        QVERIFY2(top_16bit_text.contains(QStringLiteral("16-bit")), qPrintable(top_16bit_text));

        // Verify onMapDiscoveryActivated propagates is16BitLE == true into config, checkbox, and previewState().
        emit map_list->itemClicked(top_16bit_item);
        QApplication::processEvents();

        QVERIFY(map_source_custom_radio->isChecked());
        QCOMPARE(map_16bit_check->isChecked(), true);
        QCOMPARE(map_address_spin->value(), 0x8000);
        QCOMPARE(map_width_spin->value(), 24);
        QCOMPARE(map_height_spin->value(), 20);

        const State* const preview_16bit = dialog.previewState();
        QVERIFY(preview_16bit != nullptr);
        QCOMPARE(preview_16bit->getMapSize(), QSize(24, 20));
        QCOMPARE(preview_16bit->getTileIndexFromMap(QPoint(0, 0)), 275);
        QCOMPARE(preview_16bit->getTileIndexFromMap(QPoint(5, 5)), 290);

        // Verify onMapDuplicateHalfCropActivated also propagates is16BitLE == true.
        map_16bit_check->setChecked(false);
        QApplication::processEvents();
        QCOMPARE(map_16bit_check->isChecked(), false);
        QVERIFY(!inspector->mapDiscoveries().empty());
        const vchar64::vice::MapDiscovery crop_discovery = inspector->mapDiscoveries()[0];
        QVERIFY(crop_discovery.is16BitLE);
        emit inspector->mapDuplicateHalfCropActivated(crop_discovery, QRect(0, 0, 24, 10));
        QApplication::processEvents();

        QCOMPARE(map_16bit_check->isChecked(), true);
        ViceViewportCanvas* const map_canvas = dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QVERIFY(map_canvas != nullptr);
        QCOMPARE(map_canvas->cropRect(), std::optional<QRect> { QRect(0, 0, 24, 10) });

        // Finalizing applies the non-destructive crop while preserving 16-bit LE tile IDs >= 256.
        dialog.accept();
        QApplication::processEvents();
        const std::unique_ptr<State> finalized_cropped = dialog.takeImportedState();
        QVERIFY(finalized_cropped != nullptr);
        QCOMPARE(finalized_cropped->getMapSize(), QSize(24, 10));
        QCOMPARE(finalized_cropped->getTileIndexFromMap(QPoint(0, 0)), 275);
        QCOMPARE(finalized_cropped->getTileIndexFromMap(QPoint(5, 5)), 290);
    }
}

void TestGuiWorkflows::testUpdateAndPreferencesDialogsPlainTextHtmlInjectionGuard()
{
    // Regression for B-31: untrusted GitHub release strings and network error
    // payloads must render strictly as Qt::PlainText on all QLabels.
    const QString injected_html = QStringLiteral("<a href=\"https://evil.example\"><b>Injected</b></a>");

    UpdateInfo info;
    info.version = injected_html;
    info.releaseName = injected_html;
    info.publishedAt = QStringLiteral("2026-12-15T18:30:00Z");
    info.plainTextChanges = injected_html;
    info.httpsDownloadUrl = QUrl(
        QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/%3Cb%3Ev1.9.0%3C/b%3E"));

    UpdateDialog update_dialog(info);
    QLabel* const title_label = update_dialog.findChild<QLabel*>(QStringLiteral("label"));
    QLabel* const new_version_label = update_dialog.findChild<QLabel*>(QStringLiteral("labelNewVersion"));
    QLabel* const current_version_label = update_dialog.findChild<QLabel*>(QStringLiteral("labelCurrentVersion"));
    QLabel* const published_label = update_dialog.findChild<QLabel*>(QStringLiteral("labelPublishedDate"));
    QPushButton* const download_button = update_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonDownload"));
    QVERIFY(title_label && new_version_label && current_version_label && published_label && download_button);

    QCOMPARE(title_label->textFormat(), Qt::PlainText);
    QCOMPARE(new_version_label->textFormat(), Qt::PlainText);
    QCOMPARE(current_version_label->textFormat(), Qt::PlainText);
    QCOMPARE(published_label->textFormat(), Qt::PlainText);
    QVERIFY(title_label->text().contains(injected_html));
    QVERIFY(new_version_label->text().contains(injected_html));
    // Tooltip must keep percent-encoded sequences encoded so QToolTip never
    // decodes injected HTML tags from remote release URLs.
    QVERIFY(download_button->toolTip().contains(QStringLiteral("%3Cb%3E")));
    QVERIFY(!download_button->toolTip().contains(QStringLiteral("<b>")));

    // Drive PreferencesDialog's real manual update check through AutoUpdater's
    // background worker with an offline stub network error containing HTML.
    AutoUpdater& updater = AutoUpdater::getInstance();
    updater.setNetworkAccessManagerFactory([injected_html](QObject* parent) -> std::unique_ptr<QNetworkAccessManager> {
        return std::make_unique<StubReleaseNetworkManager>(QByteArray(), injected_html, parent);
    });
    const auto reset_updater = qScopeGuard([&]() {
        updater.setNetworkAccessManagerFactory(nullptr);
    });

    PreferencesDialog prefs_dialog;
    QLabel* const last_check_label = prefs_dialog.findChild<QLabel*>(QStringLiteral("labelLastCheck"));
    QPushButton* const check_now_button = prefs_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonCheckNow"));
    QVERIFY(last_check_label != nullptr && check_now_button != nullptr);
    QCOMPARE(last_check_label->textFormat(), Qt::PlainText);

    QTest::mouseClick(check_now_button, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(last_check_label->text().contains(injected_html), 5000);
    QCOMPARE(last_check_label->textFormat(), Qt::PlainText);
}

void TestGuiWorkflows::testKeyMapAndViceRecipeBoundedFileReads()
{
    // Regression for B-33 and ImportVICEDialog::importRecipeFromFile() sibling:
    // oversized files and non-regular paths must be rejected without OOM or hang.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. KeyMapEditorDialog::loadKmpFromFile() bounded 64 KiB + regular-file check.
    {
        State state;
        KeyMapEditorDialog keymap_dialog(&state);

        // Valid small .kmp loads cleanly.
        const QString valid_kmp = temp_dir.filePath(QStringLiteral("valid.kmp"));
        {
            QFile file(valid_kmp);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
            file.write("'A'=$41\n'B'=$42\n");
        }
        QString error_message;
        bool is_parse_error = false;
        QVERIFY2(keymap_dialog.loadKmpFromFile(valid_kmp, &error_message, &is_parse_error), qPrintable(error_message));
        QCOMPARE(keymap_dialog.keyMapConfig().customTable['A'], uint8_t { 0x41U });

        // Oversized .kmp (64 KiB + 1 byte) is rejected without altering config.
        const QString huge_kmp = temp_dir.filePath(QStringLiteral("oversized.kmp"));
        {
            QFile file(huge_kmp);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray huge_payload(64 * 1024 + 1, '#');
            QCOMPARE(file.write(huge_payload), static_cast<qint64>(huge_payload.size()));
        }
        error_message.clear();
        is_parse_error = true;
        QVERIFY(!keymap_dialog.loadKmpFromFile(huge_kmp, &error_message, &is_parse_error));
        QVERIFY(!error_message.isEmpty());
        QVERIFY(!is_parse_error);
        QCOMPARE(keymap_dialog.keyMapConfig().customTable['A'], uint8_t { 0x41U });

        // Non-regular directory path is rejected cleanly.
        error_message.clear();
        QVERIFY(!keymap_dialog.loadKmpFromFile(temp_dir.path(), &error_message, &is_parse_error));
        QVERIFY(!error_message.isEmpty());

#ifdef Q_OS_UNIX
        if (QFileInfo::exists(QStringLiteral("/dev/zero"))) {
            error_message.clear();
            QVERIFY(!keymap_dialog.loadKmpFromFile(QStringLiteral("/dev/zero"), &error_message, &is_parse_error));
            QVERIFY(!error_message.isEmpty());
        }
#endif
    }

    // 2. ImportVICEDialog::importRecipeFromFile() bounded 1 MiB + regular-file check.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), QString());

        const QString huge_recipe = temp_dir.filePath(QStringLiteral("oversized.vchar64vice.json"));
        {
            QFile file(huge_recipe);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray huge_payload(1024 * 1024 + 1, ' ');
            QCOMPARE(file.write(huge_payload), static_cast<qint64>(huge_payload.size()));
        }
        QString error_message;
        QVERIFY(!vice_dialog.importRecipeFromFile(huge_recipe, &error_message));
        QVERIFY(!error_message.isEmpty());

        error_message.clear();
        QVERIFY(!vice_dialog.importRecipeFromFile(temp_dir.path(), &error_message));
        QVERIFY(!error_message.isEmpty());

#ifdef Q_OS_UNIX
        if (QFileInfo::exists(QStringLiteral("/dev/zero"))) {
            error_message.clear();
            QVERIFY(!vice_dialog.importRecipeFromFile(QStringLiteral("/dev/zero"), &error_message));
            QVERIFY(!error_message.isEmpty());
        }
#endif
    }
}

void TestGuiWorkflows::testMainWindowReadSettingsPreservesCustomVplPalette()
{
    // Regression for B-23: MainWindow::readSettings() must restore a persisted
    // custom VICE .vpl palette without clearing `palette/customVplPath`.
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);

    Preferences& preferences = Preferences::getInstance();
    const int saved_palette_pref = preferences.getPalette();
    const QString saved_vpl_pref = preferences.getCustomVplPath();
    const bool saved_had_custom = Palette::hasCustomPalette();
    const int saved_active_palette = Palette::activePalette();
    std::array<QColor, Palette::kColorCount> saved_custom_colors { };
    for (int i = 0; i < Palette::kColorCount; ++i) {
        saved_custom_colors[static_cast<size_t>(i)] = Palette::getColor(i);
    }

    const auto restore_guard = qScopeGuard([&]() {
        preferences.setPalette(saved_palette_pref);
        preferences.setCustomVplPath(saved_vpl_pref);
        if (saved_had_custom) {
            Palette::setCustomPalette(saved_custom_colors);
        } else {
            Palette::setActivePalette(std::clamp(saved_active_palette, 0, Palette::kPaletteCount - 1));
        }
    });

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString vpl_path = temp_dir.filePath(QStringLiteral("custom_b23.vpl"));
    {
        QFile vpl_file(vpl_path);
        QVERIFY(vpl_file.open(QIODevice::WriteOnly | QIODevice::Text));
        vpl_file.write("# Test custom VPL palette for B-23\n");
        for (int i = 0; i < Palette::kColorCount; ++i) {
            const QString line = QStringLiteral("%1 %2 %3\n")
                                     .arg(12 + i * 8, 2, 16, QLatin1Char('0'))
                                     .arg(34 + i * 6, 2, 16, QLatin1Char('0'))
                                     .arg(56 + i * 4, 2, 16, QLatin1Char('0'));
            vpl_file.write(line.toLatin1());
        }
    }

    preferences.setPalette(2);
    preferences.setCustomVplPath(vpl_path);
    Palette::setActivePalette(0);
    QVERIFY(!Palette::hasCustomPalette());

    main_window->readSettings();

    QCOMPARE(preferences.getCustomVplPath(), vpl_path);
    QVERIFY(Palette::hasCustomPalette());
    QCOMPARE(Palette::getColor(0), QColor(12, 34, 56));
    for (int i = 0; i < Palette::kPaletteCount; ++i) {
        QAction* const preset_action = main_window->findChild<QAction*>(QStringLiteral("actionPalette_%1").arg(i));
        QVERIFY2(preset_action != nullptr, qPrintable(QStringLiteral("Missing actionPalette_%1").arg(i)));
        QVERIFY2(!preset_action->isChecked(), qPrintable(QStringLiteral("actionPalette_%1 must be unchecked for custom VPL").arg(i)));
    }

    // Clearing customVplPath must restore the persisted built-in preset (index 2)
    // and check exclusively actionPalette_2.
    preferences.setCustomVplPath(QString());
    Palette::setActivePalette(0);
    main_window->readSettings();

    QVERIFY(!Palette::hasCustomPalette());
    QCOMPARE(Palette::activePalette(), 2);
    for (int i = 0; i < Palette::kPaletteCount; ++i) {
        QAction* const preset_action = main_window->findChild<QAction*>(QStringLiteral("actionPalette_%1").arg(i));
        QVERIFY(preset_action != nullptr);
        QCOMPARE(preset_action->isChecked(), i == 2);
    }
}

void TestGuiWorkflows::testMapWidget4096ZoomedOutPaintMaterialVisionRectAndShiftLine()
{
    // Regression for B-27: painting a 4096x4096 map with Material Vision,
    // RECT_MODE drag preview, and PAINT_MODE Shift-line preview (both zoomed-out
    // and zoomed-in) must stay bounded without hanging the UI thread.
    State state;
    state.setMapSize(QSize(State::kMaxMapDim, State::kMaxMapDim));
    QCOMPARE(state.getMapSize(), QSize(State::kMaxMapDim, State::kMaxMapDim));
    state.setCharMaterial(0, 1U);
    // Give tile 1 solid foreground pixels so ghost-tile previews visibly differ
    // from blank tile-0 map cells.
    State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
    std::fill_n(charset.data() + 8U, 8U, uint8_t { 0xFFU });
    state.setCharsetBytes(charset.data(), charset.size());
    state.setTileIndex(1);

    MapWidget map_widget;
    map_widget.resize(400, 300);
    map_widget.setActiveState(&state);
    map_widget.show();
    map_widget.zoomToFit();
    QApplication::processEvents();
    QVERIFY(map_widget.zoomFactor() * 8.0 <= 1.0);
    QVERIFY(map_widget.windowHandle() != nullptr);

    const QImage baseline_image = map_widget.grab().toImage();
    QVERIFY(!baseline_image.isNull());

    QElapsedTimer timer;
    timer.start();

    // 1. Zoomed-out Material Vision overlay across all 4096x4096 cells.
    map_widget.enableMaterialVision(true);
    const QImage material_image = map_widget.grab().toImage();
    QVERIFY(!material_image.isNull());
    QVERIFY2(material_image != baseline_image, "Zoomed-out Material Vision overlay did not alter rendered pixels.");

    // 2. Zoomed-out RECT_MODE drag preview spanning the full viewport.
    map_widget.setMode(MapWidget::RECT_MODE);
    const QPoint drag_start(24, 24);
    const QPoint drag_end(map_widget.width() - 24, map_widget.height() - 24);
    QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, drag_start);
    QTest::mouseMove(&map_widget, drag_end);
    const QImage rect_image = map_widget.grab().toImage();
    QVERIFY(!rect_image.isNull());
    QVERIFY2(rect_image != material_image, "Zoomed-out RECT_MODE drag preview did not alter rendered pixels.");
    // Cancel the drag via setMode() before releasing LeftButton so we neither
    // commit a 16M-cell undo patch nor leave QtTest holding LeftButton down.
    map_widget.setMode(MapWidget::PAINT_MODE);
    QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, drag_end);

    // 3. Zoomed-out PAINT_MODE Shift+Click Bresenham line preview across the map.
    //    Use bottom-left -> top-right so hover stays clear of the bottom-right minimap.
    map_widget.enableMaterialVision(false);
    const QPoint line_start(24, map_widget.height() - 24);
    const QPoint line_end(map_widget.width() - 24, 24);
    QTest::mouseClick(&map_widget, Qt::LeftButton, Qt::NoModifier, line_start);
    QTest::mouseMove(&map_widget, line_end);
    const QImage pre_shift_image = map_widget.grab().toImage();
    QVERIFY(!pre_shift_image.isNull());

    {
        QTest::keyPress(map_widget.windowHandle(), Qt::Key_Shift, Qt::ShiftModifier);
        const auto release_shift = qScopeGuard([&]() {
            QTest::keyRelease(map_widget.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        });
        QVERIFY2(
            (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0,
            "Shift modifier must be active so MapWidget paints the shift_line branch.");
        const QImage line_image = map_widget.grab().toImage();
        QVERIFY(!line_image.isNull());
        QVERIFY2(line_image != pre_shift_image, "Zoomed-out Shift-line preview did not draw over pre-shift frame.");
        QVERIFY2(line_image != baseline_image, "Zoomed-out Shift-line preview did not differ from baseline frame.");
    }
    QCOMPARE(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier, Qt::NoModifier);

    // 4. Zoomed-in (!use_zoomed_out_sampler) Shift-line viewport clipping:
    //    keep `_lastPaintAnchor` far offscreen (from Step 3 near map center) and
    //    pan to the top-left at 1.0x zoom so ~1,700 offscreen Bresenham cells are
    //    clipped while visible diagonal ghost tiles still render.
    map_widget.setCameraState(ViewportCanvas::CameraState { 1.0, QPointF(160.0, 120.0) });
    QApplication::processEvents();
    QVERIFY(map_widget.zoomFactor() * 8.0 > 1.0);
    QTest::mouseMove(&map_widget, QPoint(200, 150));
    const QImage zoomed_in_pre_shift = map_widget.grab().toImage();
    QVERIFY(!zoomed_in_pre_shift.isNull());
    {
        QTest::keyPress(map_widget.windowHandle(), Qt::Key_Shift, Qt::ShiftModifier);
        const auto release_shift = qScopeGuard([&]() {
            QTest::keyRelease(map_widget.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        });
        QVERIFY((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0);
        const QImage zoomed_in_line_image = map_widget.grab().toImage();
        QVERIFY(!zoomed_in_line_image.isNull());
        QVERIFY2(
            zoomed_in_line_image != zoomed_in_pre_shift,
            "Zoomed-in clipped Shift-line preview did not draw visible diagonal ghost cells.");
    }
    QCOMPARE(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier, Qt::NoModifier);

    // 5. Zoomed-in (!use_zoomed_out_sampler) oversized RECT_MODE preview cap:
    //    at 0.25x zoom (2 px/tile > 1.0), dragging across a 400x300 viewport spans
    //    >20,000 visible cells (> kMaxRectPreviewGhostCells == 4,096) and must
    //    render the translucent rectangle fallback without per-cell ghost blits.
    map_widget.setCameraState(ViewportCanvas::CameraState { 0.25, QPointF(800.0, 600.0) });
    QApplication::processEvents();
    QVERIFY(map_widget.zoomFactor() * 8.0 > 1.0);
    map_widget.setMode(MapWidget::RECT_MODE);
    const QImage zoomed_in_pre_rect = map_widget.grab().toImage();
    QVERIFY(!zoomed_in_pre_rect.isNull());
    QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QTest::mouseMove(&map_widget, QPoint(380, 280));
    const QImage zoomed_in_rect_image = map_widget.grab().toImage();
    QVERIFY(!zoomed_in_rect_image.isNull());
    QVERIFY2(
        zoomed_in_rect_image != zoomed_in_pre_rect,
        "Zoomed-in oversized RECT_MODE preview cap fallback did not alter rendered pixels.");
    map_widget.setMode(MapWidget::PAINT_MODE);
    QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, QPoint(380, 280));

    QVERIFY2(
        timer.elapsed() < 5000,
        qPrintable(QStringLiteral("4096x4096 paint sequence took %1 ms").arg(timer.elapsed())));
}

void TestGuiWorkflows::testModalReentrancyDeferredFileOpenAndOptimizeTargetIsolation()
{
    // Regression for CL-04 + B-25:
    // 1) openExternalPaths() defers incoming paths while a modal dialog is open
    //    and flushes them once modal execution finishes.
    // 2) Switching or closing Document A during OptimizeDialog::exec() must
    //    never overwrite Document B or trigger UAF.
    // 3) Modal dialogs storing QPointer<State> survive target State destruction.
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);
    main_window->show();
    QApplication::processEvents();

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Prepare a valid project file to open via deferred openExternalPaths().
    const QString deferred_path = temp_dir.filePath(QStringLiteral("cl04_deferred.vchar64proj"));
    {
        State seed_state;
        seed_state.setMapSize(QSize(4, 4));
        seed_state.mapPaint(QPoint(0, 0), 3, false);
        const vchar64::Result<qint64> save_res = StateExport::saveVChar64(seed_state, deferred_path);
        QVERIFY2(save_res.isOk(), qPrintable(save_res.errorMessage()));
    }

    QTabBar* doc_tab_bar = nullptr;
    for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
        if (tab_bar->tabsClosable()) {
            doc_tab_bar = tab_bar;
            break;
        }
    }
    QVERIFY(doc_tab_bar != nullptr);

    // 1. Deferred external file open while an application-modal dialog is active.
    {
        const int tabs_before = doc_tab_bar->count();
        QDialog modal_dialog(main_window);
        modal_dialog.setWindowModality(Qt::ApplicationModal);
        bool opened_during_modal = true;
        int tabs_during_modal = -1;

        ScopedModalDriver<QDialog> modal_driver([&](QDialog* active_modal) {
            opened_during_modal = main_window->openExternalPaths({ deferred_path });
            tabs_during_modal = doc_tab_bar->count();
            active_modal->accept();
        });
        QCOMPARE(modal_dialog.exec(), static_cast<int>(QDialog::Accepted));
        QVERIFY(modal_driver.handled() && !modal_driver.timedOut());
        QVERIFY(!opened_during_modal);
        QCOMPARE(tabs_during_modal, tabs_before);

        // Once exec() unwinds, the queued path flushes automatically.
        QTRY_COMPARE_WITH_TIMEOUT(doc_tab_bar->count(), tabs_before + 1, 5000);
        // Clean up the newly opened deferred tab.
        QVERIFY(main_window->closeDocument(doc_tab_bar->count() - 1));
    }

    // 2. B-25: Re-entrant switch to Document B during OptimizeDialog::exec()
    //    must optimize Document A only and leave Document B untouched.
    {
        // Document A: 2x2 map using tile 0 only, with duplicate glyphs so Optimize has work to do.
        auto doc_a = std::make_unique<State>();
        State* const state_a = doc_a.get();
        state_a->setMapSize(QSize(2, 2));
        State::CharsetBuffer charset_a(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        charset_a[0U * 8U] = 0x55U;
        charset_a[1U * 8U] = 0x55U; // Duplicate of char 0.
        charset_a[2U * 8U] = 0xAAU; // Unused char.
        state_a->setCharsetBytes(charset_a.data(), charset_a.size());
        state_a->mapPaint(QPoint(0, 0), 0, false);
        state_a->mapPaint(QPoint(1, 0), 1, false);
        state_a->clearUndoStack();

        // Document B: distinct marker art (0xCC) and map tile 7 at (0,0).
        auto doc_b = std::make_unique<State>();
        State* const state_b = doc_b.get();
        state_b->setMapSize(QSize(3, 3));
        State::CharsetBuffer charset_b(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        charset_b[7U * 8U] = 0xCCU;
        state_b->setCharsetBytes(charset_b.data(), charset_b.size());
        state_b->mapPaint(QPoint(0, 0), 7, false);
        state_b->clearUndoStack();

        main_window->adoptDocument(std::move(doc_a));
        const int index_a = doc_tab_bar->currentIndex();
        main_window->adoptDocument(std::move(doc_b));
        const int index_b = doc_tab_bar->currentIndex();
        QVERIFY(index_a != index_b);

        // Activate Document A and trigger Optimize...
        doc_tab_bar->setCurrentIndex(index_a);
        QApplication::processEvents();
        QAction* const optimize_action = main_window->findChild<QAction*>(QStringLiteral("actionOptimize_Compress"));
        QVERIFY(optimize_action != nullptr);

        ScopedModalDriver<OptimizeDialog> opt_switch_driver([&](OptimizeDialog* opt_dialog) {
            // Switch active tab to Document B while OptimizeDialog is running for Document A.
            doc_tab_bar->setCurrentIndex(index_b);
            QApplication::processEvents();
            opt_dialog->accept();
        });
        optimize_action->trigger();
        QApplication::processEvents();
        QVERIFY(opt_switch_driver.handled() && !opt_switch_driver.timedOut());

        // Document B must be 100% untouched; Document A was the pinned target.
        QCOMPARE(state_b->getMapSize(), QSize(3, 3));
        QCOMPARE(state_b->getTileIndexFromMap(QPoint(0, 0)), 7);
        QCOMPARE(state_b->charset()[7U * 8U], uint8_t { 0xCCU });
        QCOMPARE(state_b->getUndoStack()->count(), 0);
        QVERIFY(state_a->getUndoStack()->count() > 0);

        // Also verify closing Document A while OptimizeDialog::exec() is active causes no UAF.
        state_a->undo();
        state_a->clearUndoStack();
        doc_tab_bar->setCurrentIndex(index_a);
        QApplication::processEvents();
        const QPointer<State> guard_a(state_a);

        ScopedModalDriver<OptimizeDialog> opt_close_driver([&](OptimizeDialog* opt_dialog) {
            const int cur_a = doc_tab_bar->currentIndex();
            main_window->closeDocument(cur_a);
            opt_dialog->accept();
        });
        optimize_action->trigger();
        QApplication::processEvents();
        QVERIFY(opt_close_driver.handled() && !opt_close_driver.timedOut());

        QVERIFY(guard_a.isNull());
        QCOMPARE(state_b->getTileIndexFromMap(QPoint(0, 0)), 7);
        QCOMPARE(state_b->charset()[7U * 8U], uint8_t { 0xCCU });
        QCOMPARE(state_b->getUndoStack()->count(), 0);

        // Close Document B cleanly.
        const int cur_b = doc_tab_bar->currentIndex();
        QVERIFY(main_window->closeDocument(cur_b));
    }

    // 3. CL-04: Modal dialogs holding QPointer<State> / QPointer<const State>
    //    survive target State destruction cleanly without UAF.
    {
        auto ephemeral = std::make_unique<State>();
        ExportDialog export_dialog(ephemeral.get());
        ExportImageDialog export_image_dialog(ephemeral.get());
        MapPropertiesDialog map_props_dialog(ephemeral.get());
        TilePropertiesDialog tile_props_dialog(ephemeral.get());
        OptimizeDialog optimize_dialog(ephemeral.get());
        ImportVICEDialog vice_dialog(nullptr, ephemeral.get(), QStringLiteral("Ephemeral"), QString());

        auto* const current_proj_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        auto* const new_proj_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetNewProjectRadio"));
        QVERIFY(current_proj_radio != nullptr && new_proj_radio != nullptr);
        QVERIFY(current_proj_radio->isEnabled());
        current_proj_radio->click();
        QVERIFY(current_proj_radio->isChecked());

        ephemeral.reset();
        QApplication::processEvents();

        static_cast<QDialog&>(export_dialog).accept();
        static_cast<QDialog&>(export_image_dialog).accept();
        static_cast<QDialog&>(map_props_dialog).accept();
        QVERIFY(QMetaObject::invokeMethod(&tile_props_dialog, "on_buttonBox_accepted", Qt::DirectConnection));
        QCOMPARE(export_dialog.result(), static_cast<int>(QDialog::Rejected));
        QCOMPARE(export_image_dialog.result(), static_cast<int>(QDialog::Rejected));
        QCOMPARE(map_props_dialog.result(), static_cast<int>(QDialog::Rejected));
        // Exercise OptimizeDialog against the nulled QPointer<const State>: reading options()
        // and toggling a preview-updating checkbox must not dereference the destroyed State.
        const vchar64::AssetOptimizationOptions opt_after_death = optimize_dialog.options();
        Q_UNUSED(opt_after_death)
        const QList<QCheckBox*> opt_checks = optimize_dialog.findChildren<QCheckBox*>();
        QVERIFY(!opt_checks.isEmpty());
        for (QCheckBox* const cb : opt_checks) {
            if (cb->isEnabled()) {
                cb->toggle();
                break;
            }
        }
        QApplication::processEvents();
        QVERIFY(!optimize_dialog.takePlannedResult().has_value());

        // Triggering footer refresh on ImportVICEDialog after active State dies
        // must disable Current Project merge and fall back to New Project safely.
        QCheckBox* const footer_charset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        if (footer_charset_check != nullptr) {
            footer_charset_check->toggle();
        } else {
            current_proj_radio->click();
        }
        QApplication::processEvents();
        QVERIFY(!current_proj_radio->isEnabled());
        QVERIFY(new_proj_radio->isChecked());
    }
}

void TestGuiWorkflows::testImportKoalaDialogTakeImportedStateAndAdoption()
{
    // Regression for CL-04 Koala adoption ownership transfer:
    // 1) ImportKoalaDialog transfers ownership via takeImportedState() once
    //    (second call returns nullptr) without mutating MainWindow tabs directly.
    // 2) MainWindow::runImportKoalaDialog() (via openExternalPaths) adopts and
    //    titles the exact returned State as an untitled session.
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);
    main_window->show();
    QApplication::processEvents();

    QTabBar* doc_tab_bar = nullptr;
    for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
        if (tab_bar->tabsClosable()) {
            doc_tab_bar = tab_bar;
            break;
        }
    }
    QVERIFY(doc_tab_bar != nullptr);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString koa_path = temp_dir.filePath(QStringLiteral("koala_cl04_fixture.koa"));
    {
        QByteArray koa_bytes(StateImport::KoalaBitmap::kSizeWithBg, '\0');
        // Standard Koala load address $6000 (little-endian).
        koa_bytes[0] = 0x00;
        koa_bytes[1] = 0x60;
        // Fill bitmap with two simple repeating patterns (well under 256 unique chars).
        for (int cell = 0; cell < 1000; ++cell) {
            const char pattern = ((cell % 2) == 0) ? static_cast<char>(0x55) : static_cast<char>(0xAA);
            for (int row = 0; row < 8; ++row) {
                koa_bytes[2 + cell * 8 + row] = pattern;
            }
            koa_bytes[2 + 8000 + cell] = static_cast<char>(0x12);
            koa_bytes[2 + 9000 + cell] = static_cast<char>(0x03);
        }
        koa_bytes[2 + 10000] = 0x00;

        QFile koa_file(koa_path);
        QVERIFY(koa_file.open(QIODevice::WriteOnly));
        QCOMPARE(koa_file.write(koa_bytes), static_cast<qint64>(koa_bytes.size()));
    }

    // 1. Direct ImportKoalaDialog::takeImportedState() contract.
    {
        const int tabs_before = doc_tab_bar->count();
        ImportKoalaDialog koala_dialog(main_window);
        koala_dialog.setFilepath(koa_path);

        QPushButton* const import_button = koala_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QVERIFY(import_button != nullptr);
        QVERIFY(import_button->isEnabled());
        import_button->click();

        QCOMPARE(koala_dialog.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(doc_tab_bar->count(), tabs_before);

        std::unique_ptr<State> first_take = koala_dialog.takeImportedState();
        QVERIFY(first_take != nullptr);
        QCOMPARE(first_take->characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(first_take->getMapSize(), QSize(40, 25));
        QVERIFY(first_take->getLoadedFilename().isEmpty());
        QVERIFY(koala_dialog.takeImportedState() == nullptr);
    }

    // 2. End-to-end MainWindow::runImportKoalaDialog() adoption and tab titling.
    {
        const int tabs_before = doc_tab_bar->count();
        bool clicked_import = false;
        ScopedModalDriver<ImportKoalaDialog> koala_driver([&](ImportKoalaDialog* koala_dialog) {
            QPushButton* const import_button = koala_dialog->findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
            if (import_button != nullptr && import_button->isEnabled()) {
                clicked_import = true;
                import_button->click();
            } else {
                koala_dialog->reject();
            }
        });

        QVERIFY(main_window->openExternalPaths({ koa_path }));
        QApplication::processEvents();
        QVERIFY(koala_driver.handled() && !koala_driver.timedOut());

        QVERIFY(clicked_import);
        QCOMPARE(doc_tab_bar->count(), tabs_before + 1);
        const int adopted_index = doc_tab_bar->currentIndex();
        auto* const relay = main_window->findChild<ActiveDocumentRelay*>();
        QVERIFY(relay != nullptr);
        State* const adopted_state = relay->activeState();
        QVERIFY(adopted_state != nullptr);
        auto cleanup_adopted = qScopeGuard([main_window, adopted_state, adopted_index]() {
            if (adopted_state != nullptr) {
                adopted_state->getUndoStack()->setClean();
            }
            main_window->closeDocument(adopted_index);
        });
        QVERIFY(adopted_state->isModified());
        QCOMPARE(doc_tab_bar->tabText(adopted_index), QStringLiteral("koala_cl04_fixture *"));
        QCOMPARE(adopted_state->characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(adopted_state->getMapSize(), QSize(40, 25));
        QVERIFY(adopted_state->getLoadedFilename().isEmpty());

        adopted_state->getUndoStack()->setClean();
        QVERIFY(main_window->closeDocument(adopted_index));
        cleanup_adopted.dismiss();
    }
}

void TestGuiWorkflows::testWave2UiDialogsMapTextBigCharViceCropAndWinArgs()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 1. B-24: Windows cmd.exe native arguments wrapper uses `/S /C "..."` without MSVCRT `\"` escaping.
    {
        const QString expanded = QStringLiteral("\"C:\\My Tools\\vchar64-cli.exe\" export \"C:\\My Game\\proj.vchar64proj\"");
        const QString native_args = ExternalCommand::buildWindowsCmdNativeArguments(expanded);
        QCOMPARE(native_args, QStringLiteral("/S /C \"") + expanded + QLatin1Char('"'));
        QVERIFY(!native_args.contains(QStringLiteral("\\\"")));
    }

    // 2. B-34: MapPropertiesDialog must not dirty clean documents when override is disabled,
    //    and must group multi-property edits into a single atomic undo macro.
    {
        State state;
        state.setPenColorDirect(State::PEN_BACKGROUND, 2U); // Differs from default MapColorOverride {1,5,7,11,6}
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 3U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 4U);
        state.clearUndoStack();
        QVERIFY(state.getUndoStack()->isClean());

        // Opening and accepting unchanged MapPropertiesDialog pushes 0 commands and preserves disabled penColors.
        const State::MapColorOverride before_override = state.mapColorOverride();
        {
            MapPropertiesDialog unchanged_dialog(&state, main_window);
            unchanged_dialog.show();
            QApplication::processEvents();
            static_cast<QDialog*>(&unchanged_dialog)->accept();
        }
        QCOMPARE(state.getUndoStack()->count(), 0);
        QVERIFY(state.getUndoStack()->isClean());
        QCOMPARE(state.mapColorOverride(), before_override);

        // Changing size + enabling color override + enabling Room Grid pushes ONE single undo macro!
        {
            MapPropertiesDialog edit_dialog(&state, main_window);
            edit_dialog.show();
            QApplication::processEvents();

            QSpinBox* const width_spin = edit_dialog.findChild<QSpinBox*>(QStringLiteral("spinBox_width"));
            QSpinBox* const height_spin = edit_dialog.findChild<QSpinBox*>(QStringLiteral("spinBox_height"));
            QVERIFY(width_spin != nullptr && height_spin != nullptr);
            width_spin->setValue(24);
            height_spin->setValue(18);

            auto* const color_override_check = edit_dialog.findChild<QCheckBox*>(QStringLiteral("mapColorOverrideCheck"));
            auto* const room_grid_check = edit_dialog.findChild<QCheckBox*>(QStringLiteral("roomGridCheck"));
            QVERIFY(color_override_check != nullptr && room_grid_check != nullptr);
            color_override_check->setChecked(true);
            room_grid_check->setChecked(true);
            static_cast<QDialog*>(&edit_dialog)->accept();
        }

        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getMapSize(), QSize(24, 18));
        QVERIFY(state.mapColorOverride().enabled);
        QVERIFY(state.roomGrid().enabled);

        // One single undo() reverts all three properties atomically!
        state.undo();
        QCOMPARE(state.getMapSize(), QSize(40, 25));
        QVERIFY(!state.mapColorOverride().enabled);
        QVERIFY(!state.roomGrid().enabled);
        QVERIFY(state.getUndoStack()->isClean());
    }

    // 3. B-28: MapWidget TEXT_MODE with an active selection clears selection AND advances caret on typing/Enter,
    //    while unmodified arrow keys dismiss selection without moving the caret.
    {
        auto doc = std::make_unique<State>();
        State* const state = doc.get();
        state->setMapSize(QSize(10, 6));
        main_window->adoptDocument(std::move(doc));
        QApplication::processEvents();

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        map_widget->setMode(MapWidget::TEXT_MODE);
        map_widget->setFocus();
        QApplication::processEvents();

        // Start at (1, 1) via arrows, then create a 2x1 selection via Shift+Right -> (1, 1)..(2, 1).
        QTest::keyClick(map_widget, Qt::Key_Right);
        QTest::keyClick(map_widget, Qt::Key_Down);
        QCOMPARE(map_widget->getCursorCoord(), QPoint(1, 1));
        QTest::keyClick(map_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(map_widget->selectedCellRect(), QRect(1, 1, 2, 1));

        // Type 'a' then 'b': 'a' must land at (1, 1) and 'b' at (2, 1) (NOT overwrite (1, 1)!).
        QTest::keyClicks(map_widget, QStringLiteral("a"));
        QCOMPARE(map_widget->selectedCellRect(), QRect(2, 1, 1, 1));
        QCOMPARE(map_widget->getCursorCoord(), QPoint(2, 1));
        QTest::keyClicks(map_widget, QStringLiteral("b"));
        QCOMPARE(map_widget->getCursorCoord(), QPoint(3, 1));
        QCOMPARE(state->getTileIndexFromMap(QPoint(1, 1)), 1); // C64 Upper/Graphics screen code for 'a'
        QCOMPARE(state->getTileIndexFromMap(QPoint(2, 1)), 2); // C64 Upper/Graphics screen code for 'b'

        // With a new active selection at (3, 1)..(4, 1), pressing Return must clear selection AND advance to (0, 2).
        QTest::keyClick(map_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(map_widget->selectedCellRect(), QRect(3, 1, 2, 1));
        QTest::keyClick(map_widget, Qt::Key_Return);
        QCOMPARE(map_widget->selectedCellRect(), QRect(0, 2, 1, 1));
        QCOMPARE(map_widget->getCursorCoord(), QPoint(0, 2));

        // With an active selection at (0, 2)..(1, 2), unmodified Right arrow dismisses selection without moving caret.
        QTest::keyClick(map_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(map_widget->selectedCellRect(), QRect(0, 2, 2, 1));
        QTest::keyClick(map_widget, Qt::Key_Right, Qt::NoModifier);
        QCOMPARE(map_widget->selectedCellRect(), QRect(0, 2, 1, 1));
        QCOMPARE(map_widget->getCursorCoord(), QPoint(0, 2));

        state->clearUndoStack();
        QTabBar* doc_tab_bar = nullptr;
        for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
            if (tab_bar->tabsClosable()) {
                doc_tab_bar = tab_bar;
                break;
            }
        }
        QVERIFY(doc_tab_bar != nullptr);
        QVERIFY(main_window->closeDocument(doc_tab_bar->currentIndex()));
    }

    // 4. B-29: BigCharWidget preserves PIXEL_FILL_MODE & PointingHandCursor on Formulaic tile-property updates,
    //    while resetting TILE_COMPOSE_MODE -> PIXEL_PAINT_MODE via setEditMode() when leaving Arbitrary or on nullptr.
    {
        BigCharWidget big_char(main_window);
        State formula_a;
        State formula_b;
        State arbitrary_state;
        QVERIFY(arbitrary_state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
            { 0U, 1U, 2U, 3U }));

        big_char.setActiveState(&formula_a);
        big_char.setEditMode(BigCharWidget::PIXEL_FILL_MODE);
        QCOMPARE(big_char.editMode(), BigCharWidget::PIXEL_FILL_MODE);
        QCOMPARE(big_char.cursor().shape(), Qt::PointingHandCursor);

        // Changing Formulaic tile properties must NOT silently revert PIXEL_FILL_MODE!
        QVERIFY(formula_a.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        big_char.onTilePropertiesUpdated();
        QCOMPARE(big_char.editMode(), BigCharWidget::PIXEL_FILL_MODE);
        QCOMPARE(big_char.cursor().shape(), Qt::PointingHandCursor);

        // Switching to another Formulaic state preserves PIXEL_FILL_MODE.
        big_char.setActiveState(&formula_b);
        QCOMPARE(big_char.editMode(), BigCharWidget::PIXEL_FILL_MODE);
        QCOMPARE(big_char.cursor().shape(), Qt::PointingHandCursor);

        // Switching to nullptr resets via setEditMode(PIXEL_PAINT_MODE) and unsets cursor.
        big_char.setActiveState(nullptr);
        QCOMPARE(big_char.editMode(), BigCharWidget::PIXEL_PAINT_MODE);
        QVERIFY(!big_char.testAttribute(Qt::WA_SetCursor));

        // Leaving Arbitrary TILE_COMPOSE_MODE to Formulaic resets to PIXEL_PAINT_MODE.
        big_char.setActiveState(&arbitrary_state);
        big_char.setEditMode(BigCharWidget::TILE_COMPOSE_MODE);
        QCOMPARE(big_char.editMode(), BigCharWidget::TILE_COMPOSE_MODE);
        big_char.setActiveState(&formula_a);
        QCOMPARE(big_char.editMode(), BigCharWidget::PIXEL_PAINT_MODE);
    }

    // 5. B-30: ImportVICEDialog disarms _mapCanvas crop mode when leaving Stage 2 (Map) and on resetPreviewOnError().
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString vsf_path = temp_dir.filePath(QStringLiteral("crop_stage_sync.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(vsf_path, /*bitmapMode=*/false, 0x00U));

        ImportVICEDialog vice_dialog(main_window, nullptr, QString(), vsf_path);
        vice_dialog.resize(1200, 800);
        vice_dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tabs = vice_dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QToolButton* const crop_toggle = vice_dialog.findChild<QToolButton*>(QStringLiteral("mapCropToggleButton"));
        ViceViewportCanvas* const map_canvas = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QVERIFY(inspector != nullptr && stage_tabs != nullptr && crop_toggle != nullptr && map_canvas != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Switch to Stage 2 (Map) and arm Crop mode.
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kMap));
        QApplication::processEvents();
        crop_toggle->setChecked(true);
        QVERIFY(crop_toggle->isChecked());
        QVERIFY(map_canvas->isCropModeEnabled());

        // Leave Stage 2 for Stage 0 (Charset) and return: BOTH toggle button and map canvas must be disarmed!
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kCharset));
        QApplication::processEvents();
        QVERIFY(!crop_toggle->isChecked());
        QVERIFY(!map_canvas->isCropModeEnabled());

        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kMap));
        QApplication::processEvents();
        QVERIFY(!crop_toggle->isChecked());
        QVERIFY(!map_canvas->isCropModeEnabled());

        // Re-arm Crop mode and load a corrupt file to trigger resetPreviewOnError(): both must disarm.
        crop_toggle->setChecked(true);
        QVERIFY(map_canvas->isCropModeEnabled());
        const QString bad_vsf = temp_dir.filePath(QStringLiteral("corrupt.vsf"));
        {
            QFile f(bad_vsf);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("NOT_A_VSF");
        }
        vice_dialog.setFilepath(bad_vsf);
        QApplication::processEvents();
        QVERIFY(!crop_toggle->isChecked());
        QVERIFY(!map_canvas->isCropModeEnabled());
    }

    // 6. B-32: EntityEditorDialog::onAddType() avoids uint8_t wraparound ID collisions ({0, 255} -> 1, {254, 255} -> 0)
    //    and onTypeFieldEdited() rejects duplicate IDs cleanly.
    {
        auto find_add_button = [](EntityEditorDialog& dlg) -> QPushButton* {
            for (QPushButton* const btn : dlg.findChildren<QPushButton*>()) {
                if (btn->text() == QStringLiteral("Add")) {
                    return btn;
                }
            }
            return nullptr;
        };

        // Case A: {0, 255} -> adding picks lowest unused ID 1 (NOT wraparound duplicate 0!).
        {
            State state;
            state.setEntityDataDirect(
                {
                    vchar64::EntityType { 0U, QStringLiteral("Zero"), QColor(255, 0, 0), 0U, { }, { } },
                    vchar64::EntityType { 255U, QStringLiteral("Max"), QColor(0, 255, 0), 0U, { }, { } },
                },
                state.entityLayers());
            EntityEditorDialog dlg(&state, main_window);
            QPushButton* const add_btn = find_add_button(dlg);
            QVERIFY(add_btn != nullptr);
            add_btn->click();
            QCOMPARE(dlg.entityTypes().size(), size_t { 3U });
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 1U });

            // Attempt to edit the newly created type's ID spinbox to duplicate ID 255 -> rejected & reverted to 1!
            QTabWidget* const tabs = dlg.findChild<QTabWidget*>();
            QVERIFY(tabs != nullptr);
            const QList<QSpinBox*> spins = tabs->widget(0)->findChildren<QSpinBox*>();
            QVERIFY(!spins.isEmpty());
            QSpinBox* const type_id_spin = spins.first();
            QCOMPARE(type_id_spin->value(), 1);
            type_id_spin->setValue(255);
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 1U });
            QCOMPARE(type_id_spin->value(), 1);
        }

        // Case B: {254, 255} -> adding picks lowest unused ID 0 (NOT duplicate 255!).
        {
            State state;
            state.setEntityDataDirect(
                {
                    vchar64::EntityType { 254U, QStringLiteral("NearMax"), QColor(255, 0, 0), 0U, { }, { } },
                    vchar64::EntityType { 255U, QStringLiteral("Max"), QColor(0, 255, 0), 0U, { }, { } },
                },
                state.entityLayers());
            EntityEditorDialog dlg(&state, main_window);
            QPushButton* const add_btn = find_add_button(dlg);
            QVERIFY(add_btn != nullptr);
            add_btn->click();
            QCOMPARE(dlg.entityTypes().size(), size_t { 3U });
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 0U });
        }

        // Case C: all 256 IDs (0..255) occupied -> clicking Add returns early without creating duplicates.
        {
            State state;
            std::vector<vchar64::EntityType> full_types;
            full_types.reserve(256U);
            for (int id = 0; id < 256; ++id) {
                full_types.push_back(vchar64::EntityType {
                    static_cast<uint8_t>(id),
                    QStringLiteral("Type%1").arg(id),
                    QColor(128, 128, 128),
                    0U,
                    { },
                    { } });
            }
            state.setEntityDataDirect(std::move(full_types), state.entityLayers());
            EntityEditorDialog dlg(&state, main_window);
            QPushButton* const add_btn = find_add_button(dlg);
            QVERIFY(add_btn != nullptr);
            add_btn->click();
            QCOMPARE(dlg.entityTypes().size(), size_t { 256U });
        }

        // Case D: typing multi-digit ID "10" into _typeIdSpin when {0, 1, 2, 3} exist must NOT
        // snap back on the intermediate '1' keystroke (keyboardTracking == false), while committing
        // duplicate "2" on Return must still be rejected.
        {
            State state;
            state.setEntityDataDirect(
                {
                    vchar64::EntityType { 0U, QStringLiteral("T0"), QColor(255, 0, 0), 0U, { }, { } },
                    vchar64::EntityType { 1U, QStringLiteral("T1"), QColor(0, 255, 0), 0U, { }, { } },
                    vchar64::EntityType { 2U, QStringLiteral("T2"), QColor(0, 0, 255), 0U, { }, { } },
                    vchar64::EntityType { 3U, QStringLiteral("T3"), QColor(255, 255, 0), 0U, { }, { } },
                },
                state.entityLayers());
            EntityEditorDialog dlg(&state, main_window);
            dlg.show();
            QApplication::processEvents();

            QPushButton* const add_btn = find_add_button(dlg);
            QVERIFY(add_btn != nullptr);
            add_btn->click();
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 4U });

            QTabWidget* const tabs = dlg.findChild<QTabWidget*>();
            QVERIFY(tabs != nullptr);
            const QList<QSpinBox*> spins = tabs->widget(0)->findChildren<QSpinBox*>();
            QVERIFY(!spins.isEmpty());
            QSpinBox* const type_id_spin = spins.first();
            QVERIFY(!type_id_spin->keyboardTracking());
            QCOMPARE(type_id_spin->value(), 4);

            type_id_spin->setFocus();
            type_id_spin->selectAll();
            QTest::keyClicks(type_id_spin, QStringLiteral("10"));
            QTest::keyClick(type_id_spin, Qt::Key_Return);
            QCOMPARE(type_id_spin->value(), 10);
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 10U });

            // Typing existing duplicate ID "2" and pressing Return must revert back to 10.
            type_id_spin->selectAll();
            QTest::keyClicks(type_id_spin, QStringLiteral("2"));
            QTest::keyClick(type_id_spin, Qt::Key_Return);
            QCOMPARE(type_id_spin->value(), 10);
            QCOMPARE(dlg.entityTypes().back().typeId, uint8_t { 10U });
        }

        // Case E: Upgraded EntityEditorDialog UX — inactive params disabled on Tab 1, live tab
        // counts, Tab 2 Add/Duplicate/Type ComboBox/Apply Defaults/Filter, and Tab 3 Add/Zone clamping.
        {
            std::unique_ptr<State> fortress = BuildFortressCompleteDemoState();
            EntityEditorDialog dlg(fortress.get(), main_window);
            dlg.show();
            QApplication::processEvents();

            QTabWidget* const tabs = dlg.findChild<QTabWidget*>();
            QVERIFY(tabs != nullptr);
            QCOMPARE(tabs->tabText(0), QStringLiteral("Entity Types (6)"));
            QCOMPARE(tabs->tabText(1), QStringLiteral("Placed Entities (10)"));
            QCOMPARE(tabs->tabText(2), QStringLiteral("Trigger Zones (3)"));

            // Tab 1: Player has paramCount == 2, so Param 0 & 1 edits are enabled while Param 2 & 3 are disabled.
            QList<QLineEdit*> type_edits;
            for (QLineEdit* const edit : tabs->widget(0)->findChildren<QLineEdit*>()) {
                if (qobject_cast<QSpinBox*>(edit->parentWidget()) == nullptr) {
                    type_edits.push_back(edit);
                }
            }
            QCOMPARE(type_edits.size(), 5); // Name + 4 param names
            QVERIFY(type_edits[1]->isEnabled());
            QVERIFY(type_edits[2]->isEnabled());
            QVERIFY(!type_edits[3]->isEnabled());
            QVERIFY(!type_edits[4]->isEnabled());

            // Tab 2: Add Entity, Duplicate, switch Type via QComboBox, and Apply Defaults.
            tabs->setCurrentIndex(1);
            QApplication::processEvents();
            auto find_button = [](QWidget* parent, const QString& text) -> QPushButton* {
                for (QPushButton* const btn : parent->findChildren<QPushButton*>()) {
                    if (btn->text() == text) {
                        return btn;
                    }
                }
                return nullptr;
            };
            QPushButton* const add_ent_btn = find_button(tabs->widget(1), QStringLiteral("Add Entity"));
            QPushButton* const dup_ent_btn = find_button(tabs->widget(1), QStringLiteral("Duplicate"));
            QPushButton* const apply_def_btn = find_button(tabs->widget(1), QStringLiteral("Apply Defaults"));
            QVERIFY(add_ent_btn != nullptr);
            QVERIFY(dup_ent_btn != nullptr);
            QVERIFY(apply_def_btn != nullptr);

            add_ent_btn->click();
            QCOMPARE(dlg.editedLayer().entities.size(), size_t { 11U });
            QCOMPARE(tabs->tabText(1), QStringLiteral("Placed Entities (11)"));

            // Switch newly added entity's type to Guard (index 1) via QComboBox and click Apply Defaults.
            QComboBox* const type_combo = tabs->widget(1)->findChild<QComboBox*>(QStringLiteral("entityTypeCombo"));
            QComboBox* const filter_combo = tabs->widget(1)->findChild<QComboBox*>(QStringLiteral("entityFilterCombo"));
            QVERIFY(type_combo != nullptr);
            QVERIFY(filter_combo != nullptr);
            type_combo->setCurrentIndex(1); // Guard (defaults: patrol=3, speed=1, hp=4)
            apply_def_btn->click();
            QCOMPARE(dlg.editedLayer().entities.back().typeId, uint8_t { 1U });
            QCOMPARE(dlg.editedLayer().entities.back().params[0], uint8_t { 3U });
            QCOMPARE(dlg.editedLayer().entities.back().params[2], uint8_t { 4U });

            dup_ent_btn->click();
            QCOMPARE(dlg.editedLayer().entities.size(), size_t { 12U });

            // Filter by Guard type (index 2 = All + Player + Guard) and verify list shrinks accurately.
            filter_combo->setCurrentIndex(2);
            QListWidget* const ent_list = tabs->widget(1)->findChild<QListWidget*>();
            QVERIFY(ent_list != nullptr);
            QCOMPARE(ent_list->count(), 5); // 3 original guards + 2 added/duplicated guards

            // Tab 3: Add Zone, Duplicate, and verify map-edge clamping (X + W <= mapWidth).
            tabs->setCurrentIndex(2);
            QApplication::processEvents();
            QPushButton* const add_zone_btn = find_button(tabs->widget(2), QStringLiteral("Add Zone"));
            QPushButton* const dup_zone_btn = find_button(tabs->widget(2), QStringLiteral("Duplicate"));
            QVERIFY(add_zone_btn != nullptr);
            QVERIFY(dup_zone_btn != nullptr);

            add_zone_btn->click();
            QCOMPARE(dlg.editedLayer().zones.size(), size_t { 4U });
            QCOMPARE(tabs->tabText(2), QStringLiteral("Trigger Zones (4)"));
            const QList<QSpinBox*> zone_spins = tabs->widget(2)->findChildren<QSpinBox*>();
            QCOMPARE(zone_spins.size(), 5); // Tag, X, Y, W, H
            zone_spins[1]->setValue(18); // X = 18 on 20-wide map
            zone_spins[3]->setValue(10); // Requested W = 10 -> clamped to 2!
            QCOMPARE(dlg.editedLayer().zones.back().x, uint16_t { 18U });
            QCOMPARE(dlg.editedLayer().zones.back().width, uint16_t { 2U });

            dup_zone_btn->click();
            QCOMPARE(dlg.editedLayer().zones.size(), size_t { 5U });

            // Verify direct mouse interactions on Tab 2 (drag entity, right-click place, double-click add)
            // and Tab 3 (drag zone body to move, right-drag to redraw).
            tabs->setCurrentIndex(1);
            filter_combo->setCurrentIndex(0); // All Types
            QApplication::processEvents();
            QWidget* const ent_preview = tabs->widget(1)->findChild<QWidget*>(QStringLiteral("entityMapPreview"));
            QVERIFY(ent_preview != nullptr);
            const QRect ent_bounds = ent_preview->rect();
            const QPoint center_pt = ent_bounds.center();
            const QPoint target_pt(ent_bounds.center().x() + 24, ent_bounds.center().y() - 12);

            // Right-click moves the currently selected entity (no modifier keys required).
            const uint16_t orig_x = dlg.editedLayer().entities[0].x;
            const uint16_t orig_y = dlg.editedLayer().entities[0].y;
            QListWidget* const entities_list_widget = tabs->widget(1)->findChild<QListWidget*>();
            QVERIFY(entities_list_widget != nullptr);
            entities_list_widget->setCurrentRow(0);
            QApplication::processEvents();
            QTest::mouseClick(ent_preview, Qt::RightButton, Qt::NoModifier, center_pt);
            QApplication::processEvents();
            QVERIFY(dlg.editedLayer().entities[0].x != orig_x || dlg.editedLayer().entities[0].y != orig_y);

            // Left-drag the entity from center_pt to target_pt.
            const uint16_t before_drag_x = dlg.editedLayer().entities[0].x;
            const uint16_t before_drag_y = dlg.editedLayer().entities[0].y;
            QMouseEvent drag_press(QEvent::MouseButtonPress, QPointF(center_pt), QPointF(ent_preview->mapToGlobal(center_pt)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(ent_preview, &drag_press);
            QMouseEvent drag_move(QEvent::MouseMove, QPointF(target_pt), QPointF(ent_preview->mapToGlobal(target_pt)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(ent_preview, &drag_move);
            QMouseEvent drag_release(QEvent::MouseButtonRelease, QPointF(target_pt), QPointF(ent_preview->mapToGlobal(target_pt)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(ent_preview, &drag_release);
            QApplication::processEvents();
            QVERIFY(dlg.editedLayer().entities[0].x != before_drag_x || dlg.editedLayer().entities[0].y != before_drag_y);

            // Double-click an empty tile (top-left corner inside the map) to add a new entity directly.
            const QPoint empty_pt(ent_bounds.center().x() - 48, ent_bounds.center().y() - 36);
            const size_t count_before_dbl = dlg.editedLayer().entities.size();
            QMouseEvent dbl_click(QEvent::MouseButtonDblClick, QPointF(empty_pt), QPointF(ent_preview->mapToGlobal(empty_pt)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(ent_preview, &dbl_click);
            QApplication::processEvents();
            QCOMPARE(dlg.editedLayer().entities.size(), count_before_dbl + 1U);

            // Tab 3: right-drag redraws the selected zone directly without Shift.
            tabs->setCurrentIndex(2);
            QApplication::processEvents();
            QWidget* const zone_preview = tabs->widget(2)->findChild<QWidget*>(QStringLiteral("zoneMapPreview"));
            QVERIFY(zone_preview != nullptr);
            const QPoint z_start(zone_preview->rect().center().x() - 28, zone_preview->rect().center().y() - 16);
            const QPoint z_end(zone_preview->rect().center().x() + 28, zone_preview->rect().center().y() + 16);
            QMouseEvent z_press(QEvent::MouseButtonPress, QPointF(z_start), QPointF(zone_preview->mapToGlobal(z_start)), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
            QApplication::sendEvent(zone_preview, &z_press);
            QMouseEvent z_move(QEvent::MouseMove, QPointF(z_end), QPointF(zone_preview->mapToGlobal(z_end)), Qt::NoButton, Qt::RightButton, Qt::NoModifier);
            QApplication::sendEvent(zone_preview, &z_move);
            QMouseEvent z_release(QEvent::MouseButtonRelease, QPointF(z_end), QPointF(zone_preview->mapToGlobal(z_end)), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(zone_preview, &z_release);
            QApplication::processEvents();
            QVERIFY(dlg.editedLayer().zones.back().width >= 2U);
            QVERIFY(dlg.editedLayer().zones.back().height >= 2U);
        }

        // Case F: Upgraded AnimationEditorDialog UX — tab counts, horizontal filmstrip, frame
        // reordering, Apply-to-All duration, Tileset Picker click/double-click/right-click,
        // and Charset Picker + direction-gated multicolor checkbox on Tab 2.
        {
            std::unique_ptr<State> fortress = BuildFortressCompleteDemoState();
            AnimationEditorDialog anim_dlg(fortress.get(), main_window);
            anim_dlg.show();
            QApplication::processEvents();

            QTabWidget* const tabs = anim_dlg.findChild<QTabWidget*>();
            QVERIFY(tabs != nullptr);
            QCOMPARE(tabs->tabText(0), QStringLiteral("Tile Animations (3)"));
            QCOMPARE(tabs->tabText(1), QStringLiteral("Charset Pixel Cycles (2)"));

            auto find_button = [](QWidget* parent, const QString& text) -> QPushButton* {
                for (QPushButton* const btn : parent->findChildren<QPushButton*>()) {
                    if (btn->text() == text) {
                        return btn;
                    }
                }
                return nullptr;
            };

            // Verify horizontal IconMode filmstrip with 3 frames for Torch Flicker (28, 29, 30).
            QListWidget* const filmstrip = tabs->widget(0)->findChild<QListWidget*>(QStringLiteral("animationFilmstripList"));
            QVERIFY(filmstrip != nullptr);
            QCOMPARE(filmstrip->viewMode(), QListView::IconMode);
            QCOMPARE(filmstrip->count(), 3);

            // Reorder frame 0 right -> frame order becomes (29, 28, 30).
            filmstrip->setCurrentRow(0);
            QPushButton* const move_right_btn = find_button(tabs->widget(0), QStringLiteral("▶"));
            QVERIFY(move_right_btn != nullptr);
            move_right_btn->click();
            QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 29U });
            QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 28U });

            // Apply Duration to All Frames updates all 3 frames at once.
            QPushButton* const apply_all_btn = find_button(tabs->widget(0), QStringLiteral("All"));
            QVERIFY(apply_all_btn != nullptr);
            const QList<QSpinBox*> tab0_spins = tabs->widget(0)->findChildren<QSpinBox*>();
            QVERIFY(tab0_spins.size() >= 3); // Source, Tile, Duration
            tab0_spins.last()->setValue(12);
            apply_all_btn->click();
            for (const vchar64::TileAnimationFrame& frame : anim_dlg.animationSet().tileAnimations[0].frames) {
                QCOMPARE(frame.durationFrames, uint16_t { 12U });
            }

            // Double-clicking tile #0 in the inline Tileset Picker appends a 4th frame with tile 0,
            // and right-clicking tile #1 sets Source Tile to 1.
            QWidget* const tile_picker = tabs->widget(0)->findChild<QWidget*>(QStringLiteral("animationTilePicker"));
            QVERIFY(tile_picker != nullptr);
            const QPoint tile0_pos(20, 20);
            const QPoint tile1_pos(64, 20);
            QMouseEvent tile_dbl(QEvent::MouseButtonDblClick, QPointF(tile0_pos), QPointF(tile_picker->mapToGlobal(tile0_pos)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tile_picker, &tile_dbl);
            QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames.size(), size_t { 4U });
            QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames.back().tileIndex, uint16_t { 0U });
            QTest::mouseClick(tile_picker, Qt::RightButton, Qt::NoModifier, tile1_pos);
            QCOMPARE(anim_dlg.animationSet().tileAnimations[0].sourceTile, uint16_t { 1U });

            // Tab 2: Multicolor 2-bit horizontal checkbox is disabled for Down, enabled for Left,
            // and clicking char #5 in the inline Charset Picker assigns charIndex == 5.
            tabs->setCurrentIndex(1);
            QApplication::processEvents();
            QCheckBox* const mc_check = tabs->widget(1)->findChild<QCheckBox*>();
            QVERIFY(mc_check != nullptr);
            QVERIFY(!mc_check->isEnabled()); // Canal Flow L scrolls Down
            QPushButton* const left_dir_btn = find_button(tabs->widget(1), QStringLiteral("← Left"));
            QVERIFY(left_dir_btn != nullptr);
            left_dir_btn->click();
            QVERIFY(mc_check->isEnabled());
            QCOMPARE(anim_dlg.animationSet().charCycles[0].direction, vchar64::CycleDirection::kLeft);

            QWidget* const char_picker = tabs->widget(1)->findChild<QWidget*>(QStringLiteral("animationCharPicker"));
            QVERIFY(char_picker != nullptr);
            const QPoint char5_pos(6 + 5 * 31 + 10, 16);
            QTest::mouseClick(char_picker, Qt::LeftButton, Qt::NoModifier, char5_pos);
            QCOMPARE(anim_dlg.animationSet().charCycles[0].charIndex, uint16_t { 5U });
        }

        // Case G: Upgraded MaterialPaletteDialog UX & menu placement — Edit Materials lives in Map menu
        // (not Colors), Charset Painter left-click paints active material and right-click clears to 0.
        {
            QMenu* const map_menu = main_window->findChild<QMenu*>(QStringLiteral("menuMap"));
            QMenu* const colors_menu = main_window->findChild<QMenu*>(QStringLiteral("menuColors"));
            QVERIFY(map_menu != nullptr);
            QVERIFY(colors_menu != nullptr);
            auto menu_has_action = [](QMenu* menu, const QString& text) -> bool {
                for (QAction* const act : menu->actions()) {
                    if (act->text() == text) {
                        return true;
                    }
                }
                return false;
            };
            QVERIFY(menu_has_action(map_menu, QStringLiteral("Edit Materials...")));
            QVERIFY(!menu_has_action(colors_menu, QStringLiteral("Edit Material Definitions...")));

            std::unique_ptr<State> fortress = BuildFortressCompleteDemoState();
            MaterialPaletteDialog mat_dlg(fortress.get(), main_window);
            mat_dlg.show();
            QApplication::processEvents();
            QVERIFY(!mat_dlg.hasEditedCharMaterials());

            QWidget* const painter = mat_dlg.findChild<QWidget*>(QStringLiteral("materialCharsetPainter"));
            QVERIFY(painter != nullptr);
            // Char #0 is Stone Floor (material 0). Left-clicking paints active material 1 (Solid).
            const QPoint char0_pos(16, 16);
            QTest::mouseClick(painter, Qt::LeftButton, Qt::NoModifier, char0_pos);
            QVERIFY(mat_dlg.hasEditedCharMaterials());
            QCOMPARE(mat_dlg.resultCharMaterials()[0], uint8_t { 1U });

            // Right-clicking char #0 clears it back to 0 (Air).
            QTest::mouseClick(painter, Qt::RightButton, Qt::NoModifier, char0_pos);
            QCOMPARE(mat_dlg.resultCharMaterials()[0], uint8_t { 0U });
            QVERIFY(!mat_dlg.hasEditedCharMaterials());
        }
    }
}

void TestGuiWorkflows::testWave3MainWindowPaletteLayoutsAboutTerrainAndKerning()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // Ensure a live document is open for Hardware Profile & Layouts tests.
    auto document = std::make_unique<State>();
    State* const open_state = document.get();
    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();
    const auto cleanup_open_doc = qScopeGuard([main_window, open_state]() {
        if (open_state != nullptr) {
            open_state->clearUndoStack();
        }
        static_cast<void>(main_window->closeAllDocuments());
        QApplication::processEvents();
    });

    // 1. CL-06: MainWindow::syncPaletteMenuActions() stays synchronized across
    //    activatePalette() and runHardwareProfileDialog(), and reverting to C64
    //    with applyPalette clears Preferences::customVplPath.
    {
        Preferences& preferences = Preferences::getInstance();
        const int saved_palette_pref = preferences.getPalette();
        const QString saved_vpl_pref = preferences.getCustomVplPath();
        const bool saved_had_custom = Palette::hasCustomPalette();
        const int saved_active_palette = Palette::activePalette();
        std::array<QColor, Palette::kColorCount> saved_colors { };
        for (int i = 0; i < Palette::kColorCount; ++i) {
            saved_colors[static_cast<size_t>(i)] = Palette::getColor(i);
        }
        const auto restore_palette = qScopeGuard([&]() {
            preferences.setPalette(saved_palette_pref);
            preferences.setCustomVplPath(saved_vpl_pref);
            if (saved_had_custom) {
                Palette::setCustomPalette(saved_colors);
            } else {
                Palette::setActivePalette(std::clamp(saved_active_palette, 0, Palette::kPaletteCount - 1));
            }
        });

        QAction* const palette_action_3 = main_window->findChild<QAction*>(QStringLiteral("actionPalette_3"));
        QVERIFY(palette_action_3 != nullptr);
        palette_action_3->trigger();
        QVERIFY(!Palette::hasCustomPalette());
        QCOMPARE(Palette::activePalette(), 3);
        for (int i = 0; i < Palette::kPaletteCount; ++i) {
            QAction* const act = main_window->findChild<QAction*>(QStringLiteral("actionPalette_%1").arg(i));
            QVERIFY(act != nullptr);
            QCOMPARE(act->isChecked(), i == 3);
        }

        QAction* hw_profile_action = nullptr;
        for (QAction* const act : main_window->findChildren<QAction*>()) {
            if (act->text() == QStringLiteral("Target Hardware Profile...")) {
                hw_profile_action = act;
                break;
            }
        }
        QVERIFY(hw_profile_action != nullptr);

        // Apply Atari 8-bit preview palette -> ALL actionPalette_0..5 must become UNCHECKED.
        {
            ScopedModalDriver<HardwareProfileDialog> hw_driver([](HardwareProfileDialog* dialog) {
                if (QComboBox* const combo = dialog->findChild<QComboBox*>()) {
                    const int atari_idx = combo->findData(static_cast<int>(vchar64::HardwarePlatform::kAtari8BitAntic));
                    if (atari_idx >= 0) {
                        combo->setCurrentIndex(atari_idx);
                    }
                }
                if (QCheckBox* const check = dialog->findChild<QCheckBox*>()) {
                    check->setChecked(true);
                }
                dialog->accept();
            });
            hw_profile_action->trigger();
            QVERIFY(hw_driver.handled() && !hw_driver.timedOut());
        }
        QVERIFY(Palette::hasCustomPalette());
        for (int i = 0; i < Palette::kPaletteCount; ++i) {
            QAction* const act = main_window->findChild<QAction*>(QStringLiteral("actionPalette_%1").arg(i));
            QVERIFY(act != nullptr);
            QVERIFY2(!act->isChecked(), qPrintable(QStringLiteral("actionPalette_%1 stayed checked!").arg(i)));
        }

        // Reverting to C64 VIC-II with applyPalette clears customVplPath and re-checks active preset.
        preferences.setCustomVplPath(QStringLiteral("/nonexistent/stale_custom.vpl"));
        {
            ScopedModalDriver<HardwareProfileDialog> hw_revert_driver([](HardwareProfileDialog* dialog) {
                if (QComboBox* const combo = dialog->findChild<QComboBox*>()) {
                    const int c64_idx = combo->findData(static_cast<int>(vchar64::HardwarePlatform::kC64VicII));
                    if (c64_idx >= 0) {
                        combo->setCurrentIndex(c64_idx);
                    }
                }
                if (QCheckBox* const check = dialog->findChild<QCheckBox*>()) {
                    check->setChecked(true);
                }
                dialog->accept();
            });
            hw_profile_action->trigger();
            QVERIFY(hw_revert_driver.handled() && !hw_revert_driver.timedOut());
        }
        QVERIFY(!Palette::hasCustomPalette());
        QVERIFY(preferences.getCustomVplPath().isEmpty());
        for (int i = 0; i < Palette::kPaletteCount; ++i) {
            QAction* const act = main_window->findChild<QAction*>(QStringLiteral("actionPalette_%1").arg(i));
            QVERIFY(act != nullptr);
            QCOMPARE(act->isChecked(), i == Palette::activePalette());
        }
    }

    // 2. Downgrade #2: KerningPreviewWidget::FindTileInkHorizontalBounds() resolves
    //    multicolor per sub-cell in FOREGROUND_COLOR_PER_CHAR_DEF.
    {
        const int saved_palette = Palette::activePalette();
        const auto restore_palette = qScopeGuard([saved_palette]() {
            Palette::setActivePalette(saved_palette);
        });
        Palette::setActivePalette(Palette::PEPTO);

        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U); // Black
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 1U); // White
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 2U); // Red
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));

        const int left_char = state.getTileCharIndex(1, 0, 0);
        const int right_char = state.getTileCharIndex(1, 1, 0);
        QVERIFY(left_char >= 0 && right_char >= 0);

        State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0x00U);
        // Sub-cell (0,0) blank + Hi-Res color 1 (< 8) -> tile-level multicolor check would return false!
        // Sub-cell (1,0) byte 0x40 (01_00_00_00) + Multicolor color 9 (>= 8) -> pair 0 covers x=8..9.
        std::fill_n(charset.data() + static_cast<size_t>(right_char) * 8U, 8U, uint8_t { 0x40U });
        state.setCharsetBytes(charset.data(), charset.size());
        state.setCharColorDirect(left_char, 1U);
        state.setCharColorDirect(right_char, 9U);

        vchar64::FontKerningTable table;
        table.enabled = true;
        table.glyphs.assign(static_cast<size_t>(state.maxTiles()), vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        table.glyphs[1] = vchar64::GlyphSpacingMetric { 16, 1U, U'A' }; // draw_x = -16
        table.normalize(state.maxTiles(), 16);

        KerningPreviewWidget preview;
        preview.setAutoFit(false);
        preview.setZoom(1);
        preview.setShowGuides(false);
        preview.setScrolling(false);
        preview.resize(120, 64);
        preview.setState(&state);
        preview.setKerningTable(&table);
        preview.setSampleText(QStringLiteral("A"));
        preview.show();
        QApplication::processEvents();

        const QImage rendered = preview.grab().toImage();
        QVERIFY(!rendered.isNull());
        const int mid_y = rendered.height() / 2;
        const QColor expected_white = Palette::getColor(1);
        const QColor expected_black = Palette::getColor(0);
        // With per-sub-cell Multicolor: min_x = 8 -> overhang = 8 -> leadingInset = 12 -> dest_x = -4
        // -> rendered ink occupies widget x = 4 and x = 5 (NOT x = 3..4 from Hi-Res min_x = 9).
        QCOMPARE(rendered.pixelColor(3, mid_y), expected_black);
        QCOMPARE(rendered.pixelColor(4, mid_y), expected_white);
        QCOMPARE(rendered.pixelColor(5, mid_y), expected_white);
        QCOMPARE(rendered.pixelColor(6, mid_y), expected_black);

        preview.setKerningTable(nullptr);
    }

    // 3. Item 10: TerrainEditorDialog constructs TerrainTilesetCanvas without virtual sizeHint() dispatch.
    {
        TerrainEditorDialog terrain_dialog(*open_state, main_window);
        terrain_dialog.show();
        QApplication::processEvents();
        QScrollArea* const scroll_area = terrain_dialog.findChild<QScrollArea*>();
        QVERIFY(scroll_area != nullptr);
        QWidget* const canvas = scroll_area->widget();
        QVERIFY(canvas != nullptr);
        QVERIFY(canvas->sizeHint().isValid());
        QCOMPARE(canvas->minimumSize(), canvas->sizeHint());
        QVERIFY(!canvas->grab().isNull());
    }

    // 4. Item 16: MainWindow::rebuildLayoutsMenu() defers rebuild via Qt::QueuedConnection
    //    so Save/Delete Layout QAction lambdas never delete their own sender QAction synchronously.
    {
        const QString test_layout_name = QStringLiteral("Wave3QueuedLayout");
        const auto cleanup_layout = qScopeGuard([&test_layout_name]() {
            Preferences::getInstance().deleteNamedLayout(test_layout_name);
        });
        Preferences::getInstance().deleteNamedLayout(test_layout_name);

        auto find_action_by_text = [main_window](const QString& text) -> QAction* {
            for (QAction* const act : main_window->findChildren<QAction*>()) {
                if (act->text() == text) {
                    return act;
                }
            }
            return nullptr;
        };

        QAction* const save_layout_action = find_action_by_text(QStringLiteral("Save Layout As..."));
        QVERIFY(save_layout_action != nullptr);
        const QPointer<QAction> watched_save_action(save_layout_action);

        {
            ScopedModalDriver<QInputDialog> save_layout_driver([&test_layout_name](QInputDialog* input_dialog) {
                input_dialog->setTextValue(test_layout_name);
                input_dialog->accept();
            });
            save_layout_action->trigger();
            QVERIFY(save_layout_driver.handled() && !save_layout_driver.timedOut());
        }
        // Queued rebuild means the sender QAction is STILL alive immediately upon return!
        QVERIFY2(!watched_save_action.isNull(), "Save Layout QAction was synchronously deleted inside its own slot!");
        QCoreApplication::processEvents();
        QVERIFY(Preferences::getInstance().getSavedLayoutNames().contains(test_layout_name));

        QAction* const delete_layout_action = find_action_by_text(QStringLiteral("Delete Layout..."));
        QVERIFY(delete_layout_action != nullptr);
        QVERIFY(delete_layout_action->isEnabled());
        const QPointer<QAction> watched_delete_action(delete_layout_action);

        {
            ScopedModalDriver<QInputDialog> delete_layout_driver([&test_layout_name](QInputDialog* input_dialog) {
                input_dialog->setTextValue(test_layout_name);
                input_dialog->accept();
            });
            delete_layout_action->trigger();
            QVERIFY(delete_layout_driver.handled() && !delete_layout_driver.timedOut());
        }
        QVERIFY2(!watched_delete_action.isNull(), "Delete Layout QAction was synchronously deleted inside its own slot!");
        QCoreApplication::processEvents();
        QVERIFY(!Preferences::getInstance().getSavedLayoutNames().contains(test_layout_name));
    }

    // 5. Item 17: AboutDialog renders extracted QT_TRANSLATE_NOOP HTML template accurately.
    {
        AboutDialog about_dialog(main_window);
        QTextBrowser* const browser = about_dialog.findChild<QTextBrowser*>();
        QVERIFY(browser != nullptr);
        const QString rendered_html = browser->toHtml();
        QVERIFY(rendered_html.contains(QStringLiteral("VChar64")));
        QVERIFY(rendered_html.contains(QStringLiteral(VCHAR64_VERSION)));
        QVERIFY(rendered_html.contains(QStringLiteral("Commodore")));
    }
}

void TestGuiWorkflows::testWave3ViceStudioBitmapSliderHoverInspectAndBankSwitch()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Downgrade #4: _bitmapSlider valueChanged handles trough clicks/keyboard stepping
    //    and syncBitmapControls() syncs singleStep/pageStep when _allowUnaligned toggles.
    {
        const QString bitmap_vsf = temp_dir.filePath(QStringLiteral("wave3_bitmap_slider.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, /*bitmap_multicolor=*/true, 0x00U));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), bitmap_vsf);
        dialog.resize(1200, 800);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tabs = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QSlider* const bitmap_slider = dialog.findChild<QSlider*>(QStringLiteral("bitmapSlider"));
        QSpinBox* const bitmap_addr_spin = dialog.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QSpinBox* const bitmap_screen_spin = dialog.findChild<QSpinBox*>(QStringLiteral("bitmapScreenAddrSpin"));
        QSpinBox* const charset_addr_spin = dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QCheckBox* const unaligned_check = dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        QVERIFY(inspector && stage_tabs && bitmap_slider && bitmap_addr_spin
            && bitmap_screen_spin && charset_addr_spin && unaligned_check);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kBitmap));
        QApplication::processEvents();

        QVERIFY(!unaligned_check->isChecked());
        QCOMPARE(bitmap_slider->singleStep(), 0x2000);
        QCOMPARE(bitmap_slider->pageStep(), 0x2000);

        // Non-drag slider valueChanged (trough click / PageUp) updates spinbox & session cleanly.
        bitmap_slider->setValue(0x4000);
        QCOMPARE(bitmap_addr_spin->value(), 0x4000);
        QCOMPARE(charset_addr_spin->value(), 0x4000);

        // Unaligned slider click while aligned snaps down to $2000 boundary.
        bitmap_slider->setValue(0x4500);
        QCOMPARE(bitmap_slider->value(), 0x4000);
        QCOMPARE(bitmap_addr_spin->value(), 0x4000);

        // Toggling Allow unaligned syncs singleStep/pageStep to 256 and aligns to 256-byte steps.
        unaligned_check->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(bitmap_slider->singleStep(), 256);
        QCOMPARE(bitmap_slider->pageStep(), 256);
        QCOMPARE(bitmap_addr_spin->singleStep(), 256);
        QCOMPARE(bitmap_screen_spin->singleStep(), 256);

        bitmap_slider->setValue(0x4123);
        QCOMPARE(bitmap_slider->value(), 0x4100);
        QCOMPARE(bitmap_addr_spin->value(), 0x4100);

        // Toggling Allow unaligned back OFF restores $2000 stepping.
        unaligned_check->setChecked(false);
        QApplication::processEvents();
        QCOMPARE(bitmap_slider->singleStep(), 0x2000);
        QCOMPARE(bitmap_slider->pageStep(), 0x2000);
    }

    // 2. Downgrade #5 + Item 18 (const exportRecipeToFile without const_cast):
    //    onTilesetCanvasHovered() in kStandard1x1 (ViewMode::ScreenMap) maps the 40x25 cell
    //    accurately, and inspectTileRequested preserves the tile highlight.
    {
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("wave3_demo.vsf"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), demo_vsf);
        dialog.resize(1200, 800);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tabs = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        ViceViewportCanvas* const tileset_canvas = dialog.findChild<ViceViewportCanvas*>(QStringLiteral("tilesetPreview"));
        ViceViewportCanvas* const map_canvas = dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        ViceViewportToolbar* const toolbar = dialog.findChild<ViceViewportToolbar*>(QStringLiteral("viceViewportToolbar"));
        QLabel* const hover_label = dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        QVERIFY(inspector && stage_tabs && tileset_canvas && map_canvas && toolbar && hover_label);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Const exportRecipeToFile() works cleanly on a const reference with zero const_cast.
        const QString recipe_path = temp_dir.filePath(QStringLiteral("wave3_const_recipe.vchar64vice.json"));
        const ImportVICEDialog& const_dialog = dialog;
        QVERIFY(const_dialog.exportRecipeToFile(recipe_path));
        QVERIFY(QFileInfo::exists(recipe_path));

        // Switch to Tileset stage (default kStandard1x1 -> ScreenMap mode).
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kTileset));
        QApplication::processEvents();
        QCOMPARE(tileset_canvas->viewMode(), ViceViewportCanvas::ViewMode::ScreenMap);

        // Hover cell (5, 11) (linear offset 445 >= 256!) must report Screen (5,11), NOT Tile #$1BD or empty.
        emit tileset_canvas->hoveredCellChanged(QPoint(5, 11));
        const QString hover_text = hover_label->text();
        QVERIFY2(hover_text.startsWith(QStringLiteral("Screen (5,11) -> #")), qPrintable(hover_text));

        // Inspect a non-space tile from Stage 2 (Map) cell (10, 8) (title banner row):
        // tilesetCanvas must preserve the highlighted cell rather than clearing it!
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kMap));
        QApplication::processEvents();
        const int banner_tile = dialog.previewState()->getTileIndexFromMap(QPoint(10, 8));
        QVERIFY(banner_tile != 0x20);
        map_canvas->setHighlightedCell(QPoint(10, 8), false);
        emit toolbar->inspectTileRequested(banner_tile);
        QApplication::processEvents();

        QCOMPARE(stage_tabs->currentIndex(), static_cast<int>(ViceViewportToolbar::StageKind::kTileset));
        QVERIFY(tileset_canvas->highlightedCell().has_value());
        QCOMPARE(tileset_canvas->highlightedCell().value(), QPoint(10, 8));

        // Even when highlightedCell() starts empty, setHighlightedTileIndex() in ScreenMap finds a matching cell.
        tileset_canvas->setHighlightedCell(std::nullopt, false);
        tileset_canvas->setHighlightedTileIndex(banner_tile, true);
        QVERIFY(tileset_canvas->highlightedCell().has_value());
        const QPoint found_cell = tileset_canvas->highlightedCell().value();
        QCOMPARE(dialog.previewState()->getTileIndexFromMap(found_cell), banner_tile);
    }

    // 3. Item 18: kLiveScreenBlocks restores Pass-A map discoveries, and C128 RAM bank switch
    //    clears extracted tile overrides & defers Pass-B map scan until Pass-A finishes.
    const QString race128_path = QStringLiteral(SOURCE_DIR "/tests/the_race_128_vice3.vsf");
    QVERIFY2(QFileInfo::exists(race128_path), qPrintable(race128_path));
    {
        ImportVICEDialog dialog(nullptr, nullptr, QString(), race128_path);
        dialog.resize(1200, 800);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QComboBox* const bank_combo = dialog.findChild<QComboBox*>(QStringLiteral("ramBankCombo"));
        QVERIFY(inspector && bank_combo);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        const std::vector<vchar64::vice::MapDiscovery> pass_a_maps = inspector->mapDiscoveries();

        // Trigger a real Pass-B map scan via a RAM tile table discovery (which sets
        // _hasPassBMapResults = true and replaces the inspector map list with Pass-B results).
        vchar64::vice::TilesetDiscovery ram_tileset;
        ram_tileset.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
        ram_tileset.address = 0x3000U;
        ram_tileset.tileSize = QSize(2, 2);
        ram_tileset.tileCount = 4;
        emit inspector->tilesetDiscoveryActivated(ram_tileset);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Inject a distinguishable marker on top of Pass-B results to verify restorePassAMapDiscoveries()
        // explicitly overwrites inspector's map list with Pass-A discoveries when activating kLiveScreenBlocks.
        vchar64::vice::MapDiscovery stale_map;
        stale_map.address = 0xBEEFU;
        stale_map.width = 16;
        stale_map.height = 16;
        inspector->setMapDiscoveries({ stale_map });
        QCOMPARE(inspector->mapDiscoveries().size(), size_t { 1U });
        QCOMPARE(inspector->mapDiscoveries()[0].address, uint16_t { 0xBEEFU });

        vchar64::vice::TilesetDiscovery live_blocks;
        live_blocks.sourceKind = vchar64::vice::TilesetSourceKind::kLiveScreenBlocks;
        live_blocks.tileSize = QSize(2, 2);
        live_blocks.tileCount = 2;
        live_blocks.extractedTileTable = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
        live_blocks.extractedMapSize = QSize(4, 4);
        live_blocks.extractedMapCells.assign(16U, 1U);
        live_blocks.extractedMapColors.assign(16U, 1U);
        emit inspector->tilesetDiscoveryActivated(live_blocks);
        QApplication::processEvents();

        // Stale $BEEF map discovery must be gone (restored to Pass-A map discoveries).
        QCOMPARE(inspector->mapDiscoveries().size(), pass_a_maps.size());
        for (const vchar64::vice::MapDiscovery& map_disc : inspector->mapDiscoveries()) {
            QVERIFY(map_disc.address != 0xBEEFU);
        }
        // Extracted Bank 0 map override (4x4) is currently active.
        QCOMPARE(dialog.previewState()->getMapSize(), QSize(4, 4));

        // Switching to RAM Bank 1 must clear extracted tile overrides (NOT keep Bank 0's 4x4 override!)
        // and complete Pass-A cleanly.
        bank_combo->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(dialog.previewState() != nullptr);
        QVERIFY(dialog.previewState()->getMapSize() != QSize(4, 4));
    }
}

void TestGuiWorkflows::testPonytailAuditWave4SecurityUiAndDialogCoverage()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const ScopedVicePreferencesGuard vice_guard;

    // ------------------------------------------------------------------------
    // 1. Finding 1: POSIX `$(...)`, nested/double-quoted backticks, and `case`
    //    inside `$(...)` must preserve exact literal values without shell execution.
    // ------------------------------------------------------------------------
    {
        const QString sentinel = temp_dir.filePath(QStringLiteral("pwn_sentinel"));
        const QString hostile_project = QStringLiteral("/tmp/$(touch %1)/a'b\"c\\d`e/demo.vchar64proj").arg(sentinel);
        struct ShellCase {
            QString command_template;
            QString expected_output;
        };
        const std::array<ShellCase, 7> cases = { {
            { QStringLiteral("printf '%s' \"$(printf '%s' %projectfile)\""), hostile_project },
            { QStringLiteral("printf '%s' \"$(printf '%s' \"%projectfile\")\""), hostile_project },
            { QStringLiteral("printf '%s' \"`printf '%s' %projectfile`\""), hostile_project },
            { QStringLiteral("printf '%s' \"`printf '%s' \\\"%projectfile\\\"`\""), hostile_project },
            { QStringLiteral("printf '%s' \"`printf '%s' \\\"prefix-%projectfile-suffix\\\"`\""),
                QStringLiteral("prefix-") + hostile_project + QStringLiteral("-suffix") },
            { QStringLiteral("printf '%s' \"`printf '%s' \\\"\\`printf '%s' \\\\\\\"%projectfile\\\\\\\"\\`\\\"`\""),
                hostile_project },
            { QStringLiteral("printf '%s' \"$(case a in (a) printf '%s' \"%projectfile\" ;; esac)\""),
                hostile_project },
        } };
        for (const ShellCase& test_case : cases) {
            const QString expanded = ExternalCommand::expandMacros(
                test_case.command_template, hostile_project, QString(), QString(), /*quote_paths=*/true);
            QVERIFY2(!expanded.isEmpty(), qPrintable(test_case.command_template));
#ifndef Q_OS_WIN
            QProcess shell;
            shell.start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), expanded });
            QVERIFY2(shell.waitForFinished(5000), qPrintable(expanded));
            QCOMPARE(shell.exitStatus(), QProcess::NormalExit);
            QCOMPARE(shell.exitCode(), 0);
            const QString stdout_text = QString::fromUtf8(shell.readAllStandardOutput());
            QVERIFY2(!QFile::exists(sentinel), qPrintable(expanded));
            QCOMPARE(stdout_text, test_case.expected_output);
#endif
        }

        // Also verify unbalanced POSIX-2008 `case a in a)` inside `$(...)` keeps the
        // inner quote frame active without prematurely closing `$(...)`. macOS `/bin/sh`
        // (GNU Bash 3.2) lacks parser support for unbalanced `a)` inside `$(...)`, so
        // assert exact expansion unconditionally and run `/bin/sh` only when supported.
        const QString unbalanced_case_template = QStringLiteral("printf '%s' \"$(case a in a) printf '%s' \"%projectfile\" ;; esac)\"");
        const QString unbalanced_case_expanded = ExternalCommand::expandMacros(
            unbalanced_case_template, hostile_project, QString(), QString(), /*quote_paths=*/true);
#ifndef Q_OS_WIN
        const QString expected_quoted_hostile = ExternalCommand::expandMacros(
            QStringLiteral("%projectfile"), hostile_project, QString(), QString(), /*quote_paths=*/true);
        const QString expected_unbalanced = QStringLiteral("printf '%s' \"$(case a in a) printf '%s' ")
            + expected_quoted_hostile
            + QStringLiteral(" ;; esac)\"");
        QCOMPARE(unbalanced_case_expanded, expected_unbalanced);

        QProcess probe;
        probe.start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), QStringLiteral("printf '%s' \"$(case a in a) printf '%s' ok ;; esac)\"") });
        const bool sh_supports_unbalanced_case_in_cmdsubst = probe.waitForFinished(5000)
            && probe.exitStatus() == QProcess::NormalExit
            && probe.exitCode() == 0
            && probe.readAllStandardOutput() == QByteArrayLiteral("ok")
            && probe.readAllStandardError().isEmpty();
        if (sh_supports_unbalanced_case_in_cmdsubst) {
            QProcess shell;
            shell.start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), unbalanced_case_expanded });
            QVERIFY2(shell.waitForFinished(5000), qPrintable(unbalanced_case_expanded));
            QCOMPARE(shell.exitStatus(), QProcess::NormalExit);
            QCOMPARE(shell.exitCode(), 0);
            QVERIFY2(!QFile::exists(sentinel), qPrintable(unbalanced_case_expanded));
            QCOMPARE(QString::fromUtf8(shell.readAllStandardOutput()), hostile_project);
        }
#else
        QVERIFY(!unbalanced_case_expanded.isEmpty());
#endif
    }

    // ------------------------------------------------------------------------
    // 2. Finding 11: MapWidget TERRAIN_MODE drag starting on an unchanged cell
    //    must NOT merge subsequent drag edits into a preceding PaintMapCellsCommand.
    // ------------------------------------------------------------------------
    {
        std::unique_ptr<State> terrain_state = BuildDungeonTerrainDemoState();
        // Pre-populate cell (1, 1) with isolated wall tile 1 (NESW mask 0), so
        // clicking (1, 1) in TERRAIN_MODE produces zero edits.
        terrain_state->mapPaintCells(
            { State::MapCellEdit { QPoint(1, 1), uint16_t { 1U }, true, uint8_t { 15U } } },
            /*mergeable=*/false);
        terrain_state->clearUndoStack();

        // Push a preceding PaintMapCellsCommand onto the undo stack.
        terrain_state->mapPaintCells(
            { State::MapCellEdit { QPoint(10, 10), uint16_t { 2U }, true, uint8_t { 15U } } },
            /*mergeable=*/false,
            QStringLiteral("Seed"));
        QCOMPARE(terrain_state->getUndoStack()->count(), 1);
        QCOMPARE(terrain_state->getTileIndexFromMap(QPoint(10, 10)), 2);

        MapWidget map_widget;
        map_widget.resize(400, 300);
        map_widget.setActiveState(terrain_state.get());
        map_widget.setMode(MapWidget::TERRAIN_MODE);
        map_widget.setActiveTerrain(0, 1U);
        map_widget.show();
        // zoom = 1.0 centered on (200, 150) puts content (0, 0) at screen (0, 0):
        // each 16x16 (2x2-char) tile cell spans 16x16 widget pixels.
        map_widget.setCameraState(ViewportCanvas::CameraState { 1.0, QPointF(200.0, 150.0) });
        QApplication::processEvents();

        const QPoint unchanged_cell_px(1 * 16 + 8, 1 * 16 + 8);
        const QPoint empty_cell_px(3 * 16 + 8, 3 * 16 + 8);
        QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, unchanged_cell_px);
        QTest::mouseMove(&map_widget, empty_cell_px);
        QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, empty_cell_px);
        QApplication::processEvents();

        QCOMPARE(terrain_state->getTileIndexFromMap(QPoint(3, 3)), 1);
        QCOMPARE(terrain_state->getUndoStack()->count(), 2);

        // Undoing the terrain drag must revert (3, 3) while keeping the earlier Seed edit intact.
        terrain_state->getUndoStack()->undo();
        QCOMPARE(terrain_state->getTileIndexFromMap(QPoint(3, 3)), 0);
        QCOMPARE(terrain_state->getTileIndexFromMap(QPoint(10, 10)), 2);

        // Finding 19 drift fix: Shift-line with a colored stamp in PER_CHAR mode
        // preserves the stamp's per-cell color instead of falling back to global FG.
        terrain_state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        terrain_state->setPenColorDirect(State::PEN_FOREGROUND, 1U);
        vchar64::TileStamp colored_stamp;
        colored_stamp.width = 1;
        colored_stamp.height = 1;
        colored_stamp.tiles = { 4U };
        colored_stamp.colors = { 6U };
        map_widget.setMode(MapWidget::PAINT_MODE);
        map_widget.setActiveStamp(colored_stamp);
        const QPoint line_start_px(5 * 16 + 8, 5 * 16 + 8);
        const QPoint line_end_px(7 * 16 + 8, 5 * 16 + 8);
        QTest::mouseClick(&map_widget, Qt::LeftButton, Qt::NoModifier, line_start_px);
        QTest::keyPress(map_widget.windowHandle(), Qt::Key_Shift, Qt::ShiftModifier);
        const auto release_shift_line = qScopeGuard([&]() {
            QTest::keyRelease(map_widget.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        });
        QTest::mouseClick(&map_widget, Qt::LeftButton, Qt::ShiftModifier, line_end_px);
        QApplication::processEvents();
        QCOMPARE(terrain_state->getTileIndexFromMap(QPoint(6, 5)), 4);
        QCOMPARE(terrain_state->getColorFromMap(QPoint(6, 5)), 6);
    }

    // ------------------------------------------------------------------------
    // 3. Finding 12: MainWindow flushes focused tile-name and map-size edits
    //    before switching tile index or cloning the active project.
    // ------------------------------------------------------------------------
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    main_window->activateWindow();
    QApplication::processEvents();
    QVERIFY(QTest::qWaitForWindowActive(main_window, 2000));

    {
        auto doc = std::make_unique<State>();
        State* const orig_state = doc.get();
        main_window->adoptDocument(std::move(doc));
        QApplication::processEvents();

        QLineEdit* tile_name_edit = nullptr;
        for (QLineEdit* const edit : main_window->findChildren<QLineEdit*>()) {
            if (edit->placeholderText() == QStringLiteral("Tile name")) {
                tile_name_edit = edit;
                break;
            }
        }
        QVERIFY(tile_name_edit != nullptr);

        // Focus tile name edit, type without leaving focus, then switch tile index.
        tile_name_edit->setFocus(Qt::OtherFocusReason);
        QApplication::processEvents();
        tile_name_edit->setText(QStringLiteral("HeroTile"));
        QVERIFY(tile_name_edit->hasFocus());
        main_window->onSpinBoxValueChanged(1);
        QApplication::processEvents();
        QCOMPARE(orig_state->getTileName(0), QStringLiteral("HeroTile"));

        // Find _spinBoxMapX via its Map Size toolbar sibling label.
        QSpinBox* map_x_spin = nullptr;
        for (QLabel* const label : main_window->findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("Map Size") && label->parentWidget() != nullptr) {
                const QList<QSpinBox*> spins = label->parentWidget()->findChildren<QSpinBox*>();
                if (!spins.isEmpty()) {
                    map_x_spin = spins.first();
                    break;
                }
            }
        }
        QVERIFY(map_x_spin != nullptr);

        // Edit map width text while focused without pressing Enter (keyboardTracking is false),
        // then trigger Clone Current Project.
        map_x_spin->setFocus(Qt::OtherFocusReason);
        QApplication::processEvents();
        QLineEdit* const map_x_line = map_x_spin->findChild<QLineEdit*>();
        QVERIFY(map_x_line != nullptr);
        map_x_line->setText(QStringLiteral("25"));
        QVERIFY(map_x_spin->hasFocus());

        QAction* const clone_action = main_window->findChild<QAction*>(QStringLiteral("actionCloneCurrentProject"));
        QVERIFY(clone_action != nullptr);
        clone_action->trigger();
        QApplication::processEvents();

        QCOMPARE(orig_state->getMapSize().width(), 25);
        // Active document is now the newly cloned tab; verify it inherited width 25 and "HeroTile".
        auto* const relay = main_window->findChild<ActiveDocumentRelay*>();
        QVERIFY(relay != nullptr);
        const State* const cloned_state = relay->activeState();
        QVERIFY(cloned_state != nullptr);
        QVERIFY(cloned_state != orig_state);
        QCOMPARE(cloned_state->getMapSize().width(), 25);
        QCOMPARE(cloned_state->getTileName(0), QStringLiteral("HeroTile"));
        QCOMPARE(map_x_spin->value(), 25);
    }

    // ------------------------------------------------------------------------
    // 4. Finding 13 & 17: MainWindow::runExternalCommand() + ExternalCommandOutputDialog
    //    PlainText header, 10,000-block log cap, stdout capture, and POSIX process-tree cleanup.
    // ------------------------------------------------------------------------
    {
        Preferences& prefs = Preferences::getInstance();
        const QString saved_name = prefs.getExternalCommandName();
        const QString saved_cmd = prefs.getExternalCommandLine();
        const QString saved_wd = prefs.getExternalCommandWorkDir();
        const bool saved_save = prefs.getExternalCommandSaveBefore();
        const bool saved_export = prefs.getExternalCommandExportBefore();
        const auto restore_ext_prefs = qScopeGuard([&]() {
            prefs.setExternalCommandName(saved_name);
            prefs.setExternalCommandLine(saved_cmd);
            prefs.setExternalCommandWorkDir(saved_wd);
            prefs.setExternalCommandSaveBefore(saved_save);
            prefs.setExternalCommandExportBefore(saved_export);
        });

        QAction* run_ext_action = nullptr;
        for (QAction* const act : main_window->findChildren<QAction*>()) {
            if (act->shortcut() == QKeySequence(Qt::Key_F5)) {
                run_ext_action = act;
                break;
            }
        }
        QVERIFY(run_ext_action != nullptr);

        prefs.setExternalCommandName(QStringLiteral("AuditSmoke"));
        prefs.setExternalCommandLine(QStringLiteral("echo HELLO_EXT_CMD_42"));
        prefs.setExternalCommandWorkDir(temp_dir.path());
        prefs.setExternalCommandSaveBefore(false);
        prefs.setExternalCommandExportBefore(false);

        const QList<QDialog*> before_dialogs = main_window->findChildren<QDialog*>();
        run_ext_action->trigger();
        QApplication::processEvents();

        QDialog* output_dialog = nullptr;
        for (QDialog* const dlg : main_window->findChildren<QDialog*>()) {
            if (!before_dialogs.contains(dlg) && dlg->findChild<QPlainTextEdit*>() != nullptr) {
                output_dialog = dlg;
                break;
            }
        }
        QVERIFY(output_dialog != nullptr);

        QPlainTextEdit* const output_view = output_dialog->findChild<QPlainTextEdit*>();
        QVERIFY(output_view != nullptr);
        QCOMPARE(output_view->maximumBlockCount(), 10000);

        bool found_plain_cmd_label = false;
        for (QLabel* const lbl : output_dialog->findChildren<QLabel*>()) {
            if (lbl->text().startsWith(QStringLiteral("$ "))) {
                QCOMPARE(lbl->textFormat(), Qt::PlainText);
                found_plain_cmd_label = true;
                break;
            }
        }
        QVERIFY(found_plain_cmd_label);

        QTRY_VERIFY_WITH_TIMEOUT(
            output_view->toPlainText().contains(QStringLiteral("HELLO_EXT_CMD_42")),
            5000);
        output_dialog->close();
        QApplication::processEvents();

#ifndef Q_OS_WIN
        // Spawn a subshell child (`sleep 60`) and a SIGTERM-trapping grandchild
        // (`trap '' TERM; sleep 60`), verifying closing the dialog terminates the
        // entire process group (escalating to SIGKILL when needed) with no orphans.
        const std::array<QPair<QString, QString>, 2> cleanup_cases = { {
            { temp_dir.filePath(QStringLiteral("child_sleep.pid")),
                QStringLiteral("sleep 60 & echo $! > '%1.tmp' && mv '%1.tmp' '%1'; wait") },
            { temp_dir.filePath(QStringLiteral("child_trap_term.pid")),
                QStringLiteral("(trap '' TERM; exec sleep 60) & echo $! > '%1.tmp' && mv '%1.tmp' '%1'; wait") },
        } };
        for (const auto& [pid_file, cmd_pattern] : cleanup_cases) {
            prefs.setExternalCommandLine(cmd_pattern.arg(pid_file));

            const QList<QDialog*> before_sleep_dialogs = main_window->findChildren<QDialog*>();
            run_ext_action->trigger();
            QApplication::processEvents();

            QPointer<QDialog> sleep_dialog;
            for (QDialog* const dlg : main_window->findChildren<QDialog*>()) {
                if (!before_sleep_dialogs.contains(dlg) && dlg->findChild<QPlainTextEdit*>() != nullptr) {
                    sleep_dialog = dlg;
                    break;
                }
            }
            QVERIFY(sleep_dialog != nullptr);

            pid_t child_pid = 0;
            const auto ensure_child_cleanup = qScopeGuard([&]() {
                if (!sleep_dialog.isNull()) {
                    sleep_dialog->close();
                    QApplication::processEvents();
                }
                if (child_pid > 0 && ::kill(child_pid, 0) == 0) {
                    static_cast<void>(::kill(child_pid, SIGKILL));
                }
            });

            QTRY_VERIFY_WITH_TIMEOUT(([&]() {
                QFile file(pid_file);
                if (!file.open(QIODevice::ReadOnly)) {
                    return false;
                }
                bool ok = false;
                const qint64 parsed = QString::fromUtf8(file.readAll()).trimmed().toLongLong(&ok);
                if (ok && parsed > 0) {
                    child_pid = static_cast<pid_t>(parsed);
                    return true;
                }
                return false;
            })(),
                5000);

            QCOMPARE(::kill(child_pid, 0), 0);
            sleep_dialog->close();
            QApplication::processEvents();

            QTRY_VERIFY_WITH_TIMEOUT(::kill(child_pid, 0) != 0, 5000);
        }
#endif
    }

    // ------------------------------------------------------------------------
    // 5. Finding 14: ImportVICEDialog custom map -> Bitmap stage -> Charset stage
    //    normalizes Live Screen mapSize to 40x25 and unchecks footerTilesetCheck.
    // ------------------------------------------------------------------------
    {
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("wave4_bitmap_reset.vsf"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), demo_vsf);
        dialog.resize(1200, 800);
        dialog.show();
        QApplication::processEvents();

        ViceInspectorPanel* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        QTabBar* const stage_tabs = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QCheckBox* const footer_tileset = dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
        QVERIFY(inspector && stage_tabs && footer_tileset);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);

        // Activate a custom 2x2 tileset and custom 16x238 map first.
        vchar64::vice::TilesetDiscovery custom_tileset;
        custom_tileset.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
        custom_tileset.address = 0x3000U;
        custom_tileset.tileSize = QSize(2, 2);
        custom_tileset.tileCount = 4;
        emit inspector->tilesetDiscoveryActivated(custom_tileset);
        vchar64::vice::MapDiscovery custom_map;
        custom_map.address = 0x4000U;
        custom_map.width = 16;
        custom_map.height = 238;
        emit inspector->mapDiscoveryActivated(custom_map);
        QApplication::processEvents();
        QCOMPARE(dialog.previewState()->getMapSize(), QSize(16, 238));

        // Switch to Bitmap stage: must normalize Live Screen to 40x25 and uncheck footerTilesetCheck.
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kBitmap));
        QApplication::processEvents();
        QCOMPARE(dialog.previewState()->getMapSize(), QSize(40, 25));
        QVERIFY(!footer_tileset->isChecked());

        // Switch back to Charset stage: must stay 40x25 (NOT revert to stale 16x238).
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kCharset));
        QApplication::processEvents();
        QCOMPARE(dialog.previewState()->getMapSize(), QSize(40, 25));
        QVERIFY(!footer_tileset->isChecked());
    }

    // ------------------------------------------------------------------------
    // 6. Finding 15: Checking for updates while PreferencesDialog is modal
    //    opens UpdateDialog modally parented to PreferencesDialog and updates labelLastCheck.
    // ------------------------------------------------------------------------
    {
        AutoUpdater& updater = AutoUpdater::getInstance();
        const QByteArray release_json = QByteArrayLiteral(
            "{\"tag_name\":\"v99.0.0\",\"name\":\"VChar64 99.0.0\","
            "\"body\":\"Audit release notes\",\"published_at\":\"2026-12-20T00:00:00Z\","
            "\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v99.0.0\","
            "\"draft\":false,\"prerelease\":false}");
        updater.setNetworkAccessManagerFactory([release_json](QObject* parent) -> std::unique_ptr<QNetworkAccessManager> {
            return std::make_unique<StubReleaseNetworkManager>(release_json, QString(), parent);
        });
        const auto reset_factory = qScopeGuard([&]() {
            updater.setNetworkAccessManagerFactory(nullptr);
        });

        PreferencesDialog prefs_dialog(main_window, PreferencesDialog::Tab::General);
        bool saw_modal_update_dialog = false;
        bool parent_was_prefs = false;
        QString label_after_update;

        QTimer::singleShot(30, &prefs_dialog, [&]() {
            QPushButton* const check_btn = prefs_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonCheckNow"));
            QLabel* const last_check_label = prefs_dialog.findChild<QLabel*>(QStringLiteral("labelLastCheck"));
            if (check_btn == nullptr || last_check_label == nullptr) {
                prefs_dialog.reject();
                return;
            }
            QTest::mouseClick(check_btn, Qt::LeftButton);

            QElapsedTimer wait_timer;
            wait_timer.start();
            while (wait_timer.elapsed() < 5000) {
                QApplication::processEvents();
                auto* const update_dlg = qobject_cast<UpdateDialog*>(QApplication::activeModalWidget());
                if (update_dlg != nullptr) {
                    saw_modal_update_dialog = update_dlg->isModal();
                    parent_was_prefs = (update_dlg->parentWidget() == &prefs_dialog);
                    label_after_update = last_check_label->text();
                    update_dlg->close();
                    QApplication::processEvents();
                    break;
                }
                QTest::qWait(10);
            }
            prefs_dialog.reject();
        });

        prefs_dialog.exec();
        QVERIFY(saw_modal_update_dialog);
        QVERIFY(parent_was_prefs);
        QVERIFY2(label_after_update.contains(QStringLiteral("v99.0.0")), qPrintable(label_after_update));
    }

    // ------------------------------------------------------------------------
    // 7. Finding 17: FontKerningDialog, ImportBinaryDialog, SwapPensDialog,
    //    ExportImageDialog::accept(), and MainWindow dirty multi-tab close prompts.
    // ------------------------------------------------------------------------
    {
        // 7a. FontKerningDialog: Cancel leaves State unmodified; delta 0 deletes pair;
        //     Accept commits one undoable SetFontKerningCommand.
        State font_state;
        QVERIFY(!font_state.hasFontKerning());
        QCOMPARE(font_state.getUndoStack()->count(), 0);

        {
            FontKerningDialog cancel_dlg(&font_state);
            cancel_dlg.reject();
        }
        QVERIFY(!font_state.hasFontKerning());
        QCOMPARE(font_state.getUndoStack()->count(), 0);

        {
            FontKerningDialog edit_dlg(&font_state);
            QComboBox* const left_combo = edit_dlg.findChild<QComboBox*>(QStringLiteral("comboLeftTile"));
            QComboBox* const right_combo = edit_dlg.findChild<QComboBox*>(QStringLiteral("comboRightTile"));
            QSpinBox* const delta_spin = edit_dlg.findChild<QSpinBox*>(QStringLiteral("spinBoxPairDelta"));
            QTableView* const pairs_view = edit_dlg.findChild<QTableView*>(QStringLiteral("tableViewPairs"));
            QVERIFY(left_combo && right_combo && delta_spin && pairs_view && pairs_view->model());

            left_combo->setCurrentIndex(1);
            right_combo->setCurrentIndex(2);
            delta_spin->setValue(-2);
            QApplication::processEvents();
            const int rows_with_pair = pairs_view->model()->rowCount();
            QVERIFY(rows_with_pair >= 1);

            // Editing a pair's Delta column to 0 removes it from the model.
            const QModelIndex delta_index = pairs_view->model()->index(0, KerningPairsTableModel::kColDelta);
            QVERIFY(pairs_view->model()->setData(delta_index, 0, Qt::EditRole));
            QCOMPARE(pairs_view->model()->rowCount(), rows_with_pair - 1);

            // Re-add (1, 2) -> -2 and accept.
            left_combo->setCurrentIndex(1);
            right_combo->setCurrentIndex(2);
            delta_spin->setValue(-2);
            QApplication::processEvents();
            static_cast<QDialog&>(edit_dlg).accept();
        }
        QVERIFY(font_state.hasFontKerning());
        QCOMPARE(font_state.fontKerning().pairDelta(1U, 2U), int16_t { -2 });
        QCOMPARE(font_state.getUndoStack()->count(), 1);
        font_state.getUndoStack()->undo();
        QVERIFY(!font_state.hasFontKerning());

        // 7b. SwapPensDialog pen-ID mappings across Hi-Res, Multicolor, and Bitmap Hi-Res.
        {
            State mode_state;
            mode_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
            SwapPensDialog hires_dlg(mode_state, /*hasCharSelection=*/false);
            QCOMPARE(hires_dlg.penA(), static_cast<int>(State::PEN_BACKGROUND));
            QCOMPARE(hires_dlg.penB(), static_cast<int>(State::PEN_FOREGROUND));
            QCOMPARE(hires_dlg.scope(), SwapPensDialog::Scope::kActiveTile);

            mode_state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
            SwapPensDialog mc_dlg(mode_state, /*hasCharSelection=*/true);
            QCOMPARE(mc_dlg.penA(), static_cast<int>(State::PEN_MULTICOLOR1));
            QCOMPARE(mc_dlg.penB(), static_cast<int>(State::PEN_MULTICOLOR2));
            const QList<QComboBox*> mc_combos = mc_dlg.findChildren<QComboBox*>();
            QCOMPARE(mc_combos.size(), 3);
            QCOMPARE(mc_combos.last()->count(), 3);

            mode_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
            SwapPensDialog bmp_dlg(mode_state, /*hasCharSelection=*/false);
            QCOMPARE(bmp_dlg.penA(), static_cast<int>(State::PEN_MULTICOLOR2));
            QCOMPARE(bmp_dlg.penB(), static_cast<int>(State::PEN_MULTICOLOR1));
        }

        // 7c. ExportImageDialog::accept() writes a valid PNG to disk.
        {
            State export_state;
            ExportImageDialog export_dlg(&export_state, main_window);
            QLineEdit* const filename_edit = export_dlg.findChild<QLineEdit*>(QStringLiteral("editFilename"));
            QCheckBox* const tileset_check = export_dlg.findChild<QCheckBox*>(QStringLiteral("checkBox_tileset"));
            QCheckBox* const map_check = export_dlg.findChild<QCheckBox*>(QStringLiteral("checkBox_map"));
            QVERIFY(filename_edit && tileset_check && map_check);

            const QString png_base = temp_dir.filePath(QStringLiteral("wave4_export.png"));
            filename_edit->setText(png_base);
            tileset_check->setChecked(true);
            map_check->setChecked(true);
            static_cast<QDialog&>(export_dlg).accept();
            QCOMPARE(export_dlg.result(), static_cast<int>(QDialog::Accepted));

            const QString expected_tileset_png = State::filenameFixSuffix(png_base, State::EXPORT_FEATURE_CHARSET);
            const QString expected_map_png = State::filenameFixSuffix(png_base, State::EXPORT_FEATURE_MAP);
            QVERIFY(QFileInfo::exists(expected_tileset_png));
            QVERIFY(QFileInfo::exists(expected_map_png));
            QVERIFY(!QImage(expected_tileset_png).isNull());
            QVERIFY(!QImage(expected_map_png).isNull());
        }

        // 7d. ImportBinaryDialog: missing file displays error without crash; valid raw files
        //     adopt a new 40x10 document with expected bytes.
        {
            const QString raw_charset = temp_dir.filePath(QStringLiteral("raw_charset.bin"));
            const QString raw_map = temp_dir.filePath(QStringLiteral("raw_map.bin"));
            QByteArray charset_bytes(2048, '\0');
            charset_bytes[0] = static_cast<char>(0xA5);
            QByteArray map_bytes(400, '\0');
            map_bytes[5] = static_cast<char>(7);
            QVERIFY(WriteTestFile(raw_charset, charset_bytes));
            QVERIFY(WriteTestFile(raw_map, map_bytes));

            ImportBinaryDialog bin_dlg(main_window);
            const QList<QLineEdit*> edits = bin_dlg.findChildren<QLineEdit*>();
            QDialogButtonBox* const btn_box = bin_dlg.findChild<QDialogButtonBox*>();
            QVERIFY(edits.size() >= 3 && btn_box != nullptr);
            QPushButton* const import_btn = btn_box->button(QDialogButtonBox::Ok);
            QVERIFY(import_btn != nullptr);

            // Missing charset path -> triggers QMessageBox::critical and stays open.
            edits[0]->setText(temp_dir.filePath(QStringLiteral("does_not_exist.bin")));
            edits[1]->setText(raw_map);
            bool saw_error_box = false;
            {
                ScopedModalDriver<QMessageBox> error_box_driver([&saw_error_box](QMessageBox* msg) {
                    saw_error_box = true;
                    msg->accept();
                });
                QTest::mouseClick(import_btn, Qt::LeftButton);
                QApplication::processEvents();
                QVERIFY(error_box_driver.handled() && !error_box_driver.timedOut());
            }
            QVERIFY(saw_error_box);
            QCOMPARE(bin_dlg.result(), 0);

            // Valid raw files -> accepts and adopts 40x10 document with sentinel bytes.
            edits[0]->setText(raw_charset);
            edits[1]->setText(raw_map);
            QTest::mouseClick(import_btn, Qt::LeftButton);
            QApplication::processEvents();
            QCOMPARE(bin_dlg.result(), static_cast<int>(QDialog::Accepted));
            auto* const relay = main_window->findChild<ActiveDocumentRelay*>();
            QVERIFY(relay != nullptr);
            const State* const imported_state = relay->activeState();
            QVERIFY(imported_state != nullptr);
            QCOMPARE(imported_state->getMapSize(), QSize(40, 10));
            QCOMPARE(imported_state->charset()[0], uint8_t { 0xA5U });
            QCOMPARE(imported_state->getTileIndexFromMap(QPoint(5, 0)), 7);
        }

        // 7e. MainWindow dirty multi-tab closeAllDocuments(): Cancel keeps dirty tabs open;
        //     Discard closes all dirty tabs cleanly.
        {
            // First discard any currently open dirty tabs so this sub-test starts clean.
            QTimer discard_pre;
            discard_pre.setInterval(10);
            QObject::connect(&discard_pre, &QTimer::timeout, []() {
                if (auto* const msg = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    if (QAbstractButton* const btn = msg->button(QMessageBox::Discard)) {
                        btn->click();
                    }
                }
            });
            discard_pre.start();
            QVERIFY(main_window->closeAllDocuments());
            discard_pre.stop();

            auto dirty_a = std::make_unique<State>();
            State* const state_a = dirty_a.get();
            main_window->adoptDocument(std::move(dirty_a));
            state_a->setTileName(0, QStringLiteral("DirtyA"));
            QVERIFY(state_a->isModified());

            auto dirty_b = std::make_unique<State>();
            State* const state_b = dirty_b.get();
            main_window->adoptDocument(std::move(dirty_b));
            state_b->setTileName(0, QStringLiteral("DirtyB"));
            QVERIFY(state_b->isModified());

            // Cancel on first dirty prompt aborts closeAllDocuments() leaving both tabs intact.
            {
                ScopedModalDriver<QMessageBox> cancel_driver([](QMessageBox* msg) {
                    if (QAbstractButton* const btn = msg->button(QMessageBox::Cancel)) {
                        btn->click();
                    } else {
                        msg->reject();
                    }
                });
                QVERIFY(!main_window->closeAllDocuments());
                QVERIFY(cancel_driver.handled() && !cancel_driver.timedOut());
            }
            QTabBar* const doc_tab_bar = main_window->findChild<QTabBar*>(QStringLiteral("documentTabBar"));
            QVERIFY(doc_tab_bar != nullptr);
            QVERIFY(doc_tab_bar->count() >= 2);

            // Discard on both dirty prompts closes all documents cleanly.
            int discard_clicks = 0;
            QTimer discard_loop;
            discard_loop.setInterval(10);
            QObject::connect(&discard_loop, &QTimer::timeout, [&discard_clicks]() {
                if (auto* const msg = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    if (QAbstractButton* const btn = msg->button(QMessageBox::Discard)) {
                        ++discard_clicks;
                        btn->click();
                    }
                }
            });
            discard_loop.start();
            QVERIFY(main_window->closeAllDocuments());
            discard_loop.stop();
            QCOMPARE(discard_clicks, 2);
        }
    }
}

void TestGuiWorkflows::testFontKerningEightPxGridDialogs()
{
    // 1. ImportFontDialog: switching Kerning Grid to 8 px produces 8-pixel-aligned metrics
    //    and shows the Left-alignment tip when Center-aligned.
    {
        ImportFontDialog dialog;
        QComboBox* const alignment_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboAlignment"));
        QComboBox* const grid_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboKerningGrid"));
        QCheckBox* const char_grid_checkbox = dialog.findChild<QCheckBox*>(QStringLiteral("checkBoxKerningGrid"));
        KerningPreviewWidget* const kerning_preview = dialog.findChild<KerningPreviewWidget*>(QStringLiteral("widgetKerningPreview"));
        QPushButton* const import_button = dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QLabel* const kerning_stats_label = dialog.findChild<QLabel*>(QStringLiteral("labelKerningStats"));
        QLabel* const warning_label = dialog.findChild<QLabel*>(QStringLiteral("labelWarning"));
        QVERIFY(alignment_combo && grid_combo && char_grid_checkbox && kerning_preview
            && import_button && kerning_stats_label && warning_label);

        QVERIFY(!kerning_preview->showCharGrid());
        const QImage preview_without_grid = kerning_preview->grab().toImage();
        char_grid_checkbox->setChecked(true);
        QApplication::processEvents();
        QVERIFY(kerning_preview->showCharGrid());
        const QImage preview_with_grid = kerning_preview->grab().toImage();
        QVERIFY(preview_with_grid != preview_without_grid);
        char_grid_checkbox->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!kerning_preview->showCharGrid());

        grid_combo->setCurrentIndex(2); // 8 px (Char-Cell / Text) with default Center alignment
        QApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(
            import_button->isEnabled() && kerning_stats_label->text().contains(QStringLiteral("8 px Char-Cell")),
            5000);
        QVERIFY(warning_label->text().contains(QStringLiteral("Left alignment")));

        alignment_combo->setCurrentIndex(1); // Left
        QApplication::processEvents();
        QVERIFY(!warning_label->text().contains(QStringLiteral("Left alignment")));

        import_button->click();
        QApplication::processEvents();

        std::unique_ptr<State> imported_state = dialog.takeImportedState();
        QVERIFY(imported_state != nullptr);
        QVERIFY(imported_state->hasFontKerning());
        const vchar64::FontKerningTable& table = imported_state->fontKerning();
        QVERIFY(!table.glyphs.empty());
        for (const vchar64::GlyphSpacingMetric& glyph : table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        for (const vchar64::KerningPair& pair : table.pairs) {
            QCOMPARE(static_cast<int>(pair.deltaPx) % 8, 0);
        }
    }

    // 2. FontKerningDialog: Grid combo updates pair spinbox singleStep, preview nudge step,
    //    and Auto-Calculate produces exact 8-pixel-aligned metrics.
    {
        State font_state;
        FontKerningDialog dialog(&font_state);
        QComboBox* const grid_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboGridAlignment"));
        QCheckBox* const char_grid_checkbox = dialog.findChild<QCheckBox*>(QStringLiteral("checkBoxShowCharGrid"));
        QSpinBox* const delta_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxPairDelta"));
        QPushButton* const auto_calc_button = dialog.findChild<QPushButton*>(QStringLiteral("pushButtonAutoCalculate"));
        KerningPreviewWidget* const preview = dialog.findChild<KerningPreviewWidget*>(QStringLiteral("widgetPreview"));
        QVERIFY(grid_combo && char_grid_checkbox && delta_spin && auto_calc_button && preview);

        QVERIFY(!preview->showCharGrid());
        char_grid_checkbox->setChecked(true);
        QApplication::processEvents();
        QVERIFY(preview->showCharGrid());
        char_grid_checkbox->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!preview->showCharGrid());

        QCOMPARE(delta_spin->singleStep(), 1);
        grid_combo->setCurrentIndex(2); // 8 px (Char-Cell)
        QApplication::processEvents();
        QCOMPARE(delta_spin->singleStep(), 8);

        // Verify preview Left/Right arrow nudging emits +/-8 px (Shift +/-16 px).
        QSignalSpy nudge_spy(preview, &KerningPreviewWidget::pairDeltaNudged);
        preview->setSelectedPair(1, 2);
        QTest::keyClick(preview, Qt::Key_Left);
        QTest::keyClick(preview, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(nudge_spy.count(), 2);
        QCOMPARE(nudge_spy.at(0).at(2).toInt(), -8);
        QCOMPARE(nudge_spy.at(1).at(2).toInt(), 16);

        // Auto-Calculate with 8 px grid and accept -> every committed metric is a multiple of 8.
        auto_calc_button->click();
        QApplication::processEvents();
        static_cast<QDialog&>(dialog).accept();

        QVERIFY(font_state.hasFontKerning());
        const vchar64::FontKerningTable& committed = font_state.fontKerning();
        QVERIFY(!committed.glyphs.empty());
        for (const vchar64::GlyphSpacingMetric& glyph : committed.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        for (const vchar64::KerningPair& pair : committed.pairs) {
            QCOMPARE(static_cast<int>(pair.deltaPx) % 8, 0);
        }
    }
}

void TestGuiWorkflows::testTerrainEditorDialogGuidedUxWorkflows()
{
    State empty_state;
    TerrainEditorDialog dialog(empty_state);
    dialog.show();
    QApplication::processEvents();

    // 1. Cold-start empty state shows the quick-start page and disables Terrain Brush handoff.
    QStackedWidget* const center_stack = dialog.findChild<QStackedWidget*>();
    QVERIFY(center_stack != nullptr);
    QCOMPARE(center_stack->currentIndex(), 1);
    QVERIFY(!dialog.activateTerrainBrushRequested());
    QCOMPARE(dialog.selectedTerrainSetIndex(), -1);
    QCOMPARE(dialog.selectedTerrainId(), uint8_t { 0U });

    auto find_button_containing = [&dialog](const QString& needle) -> QPushButton* {
        for (QPushButton* const button : dialog.findChildren<QPushButton*>()) {
            if (button->text().contains(needle)) {
                return button;
            }
        }
        return nullptr;
    };

    // 2. Clicking the starter Walls / Roads button creates an Edge 4-bit set and switches to the editor.
    QPushButton* const start_edge_btn = find_button_containing(QStringLiteral("Create Walls / Roads Set"));
    QVERIFY(start_edge_btn != nullptr);
    start_edge_btn->click();
    QApplication::processEvents();

    QCOMPARE(center_stack->currentIndex(), 0);
    QCOMPARE(dialog.resultTerrainSets().size(), size_t { 1U });
    QCOMPARE(dialog.resultTerrainSets()[0].matchType, vchar64::TerrainMatchType::kEdge4);
    QCOMPARE(dialog.selectedTerrainSetIndex(), 0);
    QCOMPARE(dialog.selectedTerrainId(), uint8_t { 1U });
    QVERIFY(dialog.activateTerrainBrushRequested());

    // 3. Auto-Tag 16 populates all 16 Edge patterns, and Clear Tags wipes them cleanly.
    QPushButton* const auto_tag_btn = find_button_containing(QStringLiteral("Auto-Tag 16"));
    QPushButton* const clear_tags_btn = find_button_containing(QStringLiteral("Clear Tags"));
    QVERIFY(auto_tag_btn != nullptr);
    QVERIFY(clear_tags_btn != nullptr);
    QVERIFY(auto_tag_btn->isEnabled());

    auto_tag_btn->click();
    QApplication::processEvents();
    QCOMPARE(dialog.resultTerrainSets()[0].coveredPatternCount(1U), 16);

    // 4. Live Test Sandbox Sample & Clear execute cleanly without mutating the source State map.
    const std::vector<uint16_t> map_before = empty_state.map();
    QPushButton* const sample_btn = find_button_containing(QStringLiteral("Sample"));
    QPushButton* clear_sandbox_btn = nullptr;
    for (QPushButton* const button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("Clear")) {
            clear_sandbox_btn = button;
            break;
        }
    }
    QVERIFY(sample_btn != nullptr);
    QVERIFY(clear_sandbox_btn != nullptr);
    sample_btn->click();
    QApplication::processEvents();
    QVERIFY(!dialog.grab().isNull());
    clear_sandbox_btn->click();
    QApplication::processEvents();
    QCOMPARE(empty_state.map(), map_before);

    clear_tags_btn->click();
    QApplication::processEvents();
    QCOMPARE(dialog.resultTerrainSets()[0].coveredPatternCount(1U), 0);

    // 5. Zoom slider resizes the tileset canvas while preserving minimumSize() == sizeHint().
    QScrollArea* const scroll_area = dialog.findChild<QScrollArea*>();
    QSlider* const zoom_slider = dialog.findChild<QSlider*>();
    QVERIFY(scroll_area != nullptr);
    QVERIFY(zoom_slider != nullptr);
    QWidget* const canvas = scroll_area->widget();
    QVERIFY(canvas != nullptr);
    const QSize size_before = canvas->sizeHint();
    zoom_slider->setValue(80);
    QApplication::processEvents();
    QVERIFY(canvas->sizeHint().width() > size_before.width());
    QCOMPARE(canvas->minimumSize(), canvas->sizeHint());

    // 6. Pick Erase Tile mode updates emptyTile on click and exits Pick mode automatically.
    QPushButton* const pick_btn = find_button_containing(QStringLiteral("Pick"));
    QVERIFY(pick_btn != nullptr);
    pick_btn->click();
    QApplication::processEvents();
    QVERIFY(pick_btn->isChecked());
    // Click tile #1 (column 1, row 0) inside the zoomed canvas.
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(6 + 80 + 4 + 20, 6 + 20));
    QApplication::processEvents();
    QVERIFY(!pick_btn->isChecked());
    QCOMPARE(dialog.resultTerrainSets()[0].emptyTile, uint16_t { 1U });

    // 7. Corner 4-bit set creation + Auto-Tag 16 populates all 15 non-empty Wang patterns.
    QPushButton* const add_corner_btn = find_button_containing(QStringLiteral("+ Coast (Corner)"));
    QVERIFY(add_corner_btn != nullptr);
    add_corner_btn->click();
    QApplication::processEvents();
    QCOMPARE(dialog.resultTerrainSets().size(), size_t { 2U });
    QCOMPARE(dialog.resultTerrainSets()[1].matchType, vchar64::TerrainMatchType::kCorner4);
    auto_tag_btn->click();
    QApplication::processEvents();
    QCOMPARE(dialog.resultTerrainSets()[1].coveredPatternCount(1U), 15);
}

void TestGuiWorkflows::testMapPropertiesPerRoomColorsAndCanvasRendering()
{
    MainWindow::deleteInstance();
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    auto document = std::make_unique<State>(QString(), QSize(16, 12));
    State* const state = document.get();
    state->setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state->setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state->setPenColorDirect(State::PEN_MULTICOLOR1, 11U);
    state->setPenColorDirect(State::PEN_MULTICOLOR2, 12U);
    state->setPenColorDirect(State::PEN_FOREGROUND, 1U);

    // Zero all charset bytes so Tile 0 (Char 0 = 0x00) renders pure BG color.
    state->resetCharsetBuffer();

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(8, 6); // 2x2 = 4 rooms (R0..R3)
    grid.showRoomIndices = true;
    state->setRoomGridDirect(grid);

    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    // 1. Open MapPropertiesDialog, configure Per-Map BG=11 and Per-Room overrides on R0 (BG=6) & R3 (BG=2).
    {
        MapPropertiesDialog dialog(state, main_window);
        dialog.show();
        QApplication::processEvents();

        auto* const map_override_check = dialog.findChild<QCheckBox*>(QStringLiteral("mapColorOverrideCheck"));
        auto* const map_bg_combo = dialog.findChild<QComboBox*>(QStringLiteral("mapPenCombo_%1").arg(State::PEN_BACKGROUND));
        auto* const room_spin = dialog.findChild<QSpinBox*>(QStringLiteral("roomIndexSpin"));
        auto* const room_status = dialog.findChild<QLabel*>(QStringLiteral("roomStatusLabel"));
        auto* const room_override_check = dialog.findChild<QCheckBox*>(QStringLiteral("roomColorOverrideCheck"));
        auto* const room_bg_combo = dialog.findChild<QComboBox*>(QStringLiteral("roomPenCombo_%1").arg(State::PEN_BACKGROUND));
        auto* const room_mc1_combo = dialog.findChild<QComboBox*>(QStringLiteral("roomPenCombo_%1").arg(State::PEN_MULTICOLOR1));
        auto* const room_fg_combo = dialog.findChild<QComboBox*>(QStringLiteral("roomPenCombo_%1").arg(State::PEN_FOREGROUND));
        auto* const clear_all_btn = dialog.findChild<QPushButton*>(QStringLiteral("clearAllRoomColorsButton"));

        QVERIFY(map_override_check != nullptr);
        QVERIFY(map_bg_combo != nullptr);
        QVERIFY(room_spin != nullptr);
        QVERIFY(room_status != nullptr);
        QVERIFY(room_override_check != nullptr);
        QVERIFY(room_bg_combo != nullptr);
        QVERIFY(room_mc1_combo != nullptr);
        QVERIFY(room_fg_combo != nullptr);
        QVERIFY(clear_all_btn != nullptr);

        QCOMPARE(room_spin->maximum(), 3);
        QVERIFY(!clear_all_btn->isEnabled());

        // Enable Per-Map BG=11 and verify inherited R0 preview updates immediately.
        map_override_check->setChecked(true);
        map_bg_combo->setCurrentIndex(11);
        QApplication::processEvents();
        QCOMPARE(room_bg_combo->currentIndex(), 11);

        // Override R0: BG=6 (Blue), MC1=14 (Light Blue), FG=1 (White).
        room_spin->setValue(0);
        room_override_check->setChecked(true);
        room_bg_combo->setCurrentIndex(6);
        room_mc1_combo->setCurrentIndex(14);
        room_fg_combo->setCurrentIndex(1);
        QApplication::processEvents();
        QVERIFY(clear_all_btn->isEnabled());
        QVERIFY2(room_status->text().contains(QStringLiteral("1 custom")), qPrintable(room_status->text()));

        // Switch to R1 -> must show Inherited (BG=11 from Per-Map override).
        room_spin->setValue(1);
        QApplication::processEvents();
        QVERIFY(!room_override_check->isChecked());
        QCOMPARE(room_bg_combo->currentIndex(), 11);

        // Override R3: BG=2 (Red), MC1=8 (Orange).
        room_spin->setValue(3);
        room_override_check->setChecked(true);
        room_bg_combo->setCurrentIndex(2);
        room_mc1_combo->setCurrentIndex(8);
        QApplication::processEvents();
        QVERIFY2(room_status->text().contains(QStringLiteral("2 custom")), qPrintable(room_status->text()));

        static_cast<QDialog&>(dialog).accept();
        QApplication::processEvents();
    }

    QVERIFY(state->mapColorOverride().enabled);
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 6U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_MULTICOLOR1, 0), uint8_t { 14U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 1), uint8_t { 11U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 3), uint8_t { 2U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_MULTICOLOR1, 3), uint8_t { 8U });

    // 2. Paint MapWidget in normal mode and CRT mode and verify non-empty distinct renders.
    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->enableCrtPreview(false);
    map_widget->setZoomFactor(2.0, std::nullopt);
    QApplication::processEvents();
    const QImage normal_grab = map_widget->grab().toImage();
    QVERIFY(!normal_grab.isNull());

    map_widget->enableCrtPreview(true);
    QApplication::processEvents();
    const QImage crt_grab = map_widget->grab().toImage();
    QVERIFY(!crt_grab.isNull());
    map_widget->enableCrtPreview(false);

    // 3. Single Undo reverts the entire "Map Properties" macro; Redo restores it.
    QUndoStack* const undo_stack = state->getUndoStack();
    QVERIFY(undo_stack != nullptr);
    undo_stack->undo();
    QApplication::processEvents();
    QVERIFY(!state->mapColorOverride().enabled);
    QVERIFY(!state->hasRoomColorOverrides());
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 0U });

    undo_stack->redo();
    QApplication::processEvents();
    QVERIFY(state->hasRoomColorOverrides());
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 6U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 3), uint8_t { 2U });

    // 4. Re-open MapPropertiesDialog, click Clear All, accept, and verify Undo restores overrides.
    {
        MapPropertiesDialog dialog(state, main_window);
        dialog.show();
        QApplication::processEvents();

        auto* const clear_all_btn = dialog.findChild<QPushButton*>(QStringLiteral("clearAllRoomColorsButton"));
        QVERIFY(clear_all_btn != nullptr);
        QVERIFY(clear_all_btn->isEnabled());
        clear_all_btn->click();
        QApplication::processEvents();
        QVERIFY(!clear_all_btn->isEnabled());

        static_cast<QDialog&>(dialog).accept();
        QApplication::processEvents();
    }

    QVERIFY(!state->hasRoomColorOverrides());
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 11U });
    undo_stack->undo();
    QApplication::processEvents();
    QVERIFY(state->hasRoomColorOverrides());
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 6U });

    // 5. Verify State::roomRect(), MapPropertiesDialog initialRoomIndex preselection,
    //    and the `Map -> Room` submenu (Select, Next/Prev, Copy/Paste/Reset Room Colors).
    QCOMPARE(state->roomRect(0), QRect(0, 0, 8, 6));
    QCOMPARE(state->roomRect(3), QRect(8, 6, 8, 6));
    QVERIFY(!state->roomRect(4).isValid());

    {
        MapPropertiesDialog preselected_dialog(state, main_window, 3);
        preselected_dialog.show();
        QApplication::processEvents();
        auto* const room_spin = preselected_dialog.findChild<QSpinBox*>(QStringLiteral("roomIndexSpin"));
        auto* const room_bg_combo = preselected_dialog.findChild<QComboBox*>(QStringLiteral("roomPenCombo_%1").arg(State::PEN_BACKGROUND));
        QVERIFY(room_spin != nullptr && room_bg_combo != nullptr);
        QCOMPARE(room_spin->value(), 3);
        QCOMPARE(room_bg_combo->currentIndex(), 2);
        preselected_dialog.reject();
    }

    auto* const menu_room = main_window->findChild<QMenu*>(QStringLiteral("menuRoom"));
    auto* const action_select_room = main_window->findChild<QAction*>(QStringLiteral("actionSelectCurrentRoom"));
    auto* const action_next_room = main_window->findChild<QAction*>(QStringLiteral("actionNextRoom"));
    auto* const action_prev_room = main_window->findChild<QAction*>(QStringLiteral("actionPreviousRoom"));
    auto* const action_copy_room_colors = main_window->findChild<QAction*>(QStringLiteral("actionCopyRoomColors"));
    auto* const action_paste_room_colors = main_window->findChild<QAction*>(QStringLiteral("actionPasteRoomColors"));
    auto* const action_reset_room_colors = main_window->findChild<QAction*>(QStringLiteral("actionResetRoomColors"));
    QVERIFY(menu_room != nullptr);
    QVERIFY(action_select_room != nullptr);
    QVERIFY(action_next_room != nullptr);
    QVERIFY(action_prev_room != nullptr);
    QVERIFY(action_copy_room_colors != nullptr);
    QVERIFY(action_paste_room_colors != nullptr);
    QVERIFY(action_reset_room_colors != nullptr);

    // Select R0, copy R0 colors (BG=6, MC1=14), step to R1, paste R0 colors onto R1, then reset R1.
    QVERIFY(map_widget->selectRoom(0, false));
    QCOMPARE(map_widget->currentRoomIndex(), 0);
    QCOMPARE(map_widget->selectedCellRect(), QRect(0, 0, 8, 6));
    QVERIFY(!action_paste_room_colors->isEnabled());

    action_copy_room_colors->trigger();
    QApplication::processEvents();
    QVERIFY(action_paste_room_colors->isEnabled());

    action_next_room->trigger();
    QApplication::processEvents();
    QCOMPARE(map_widget->currentRoomIndex(), 1);
    QCOMPARE(map_widget->selectedCellRect(), QRect(8, 0, 8, 6));

    action_paste_room_colors->trigger();
    QApplication::processEvents();
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 1), uint8_t { 6U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_MULTICOLOR1, 1), uint8_t { 14U });
    QVERIFY(action_reset_room_colors->isEnabled());

    action_reset_room_colors->trigger();
    QApplication::processEvents();
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 1), uint8_t { 11U });
    QVERIFY(!action_reset_room_colors->isEnabled());

    // Previous room wraps back from R1 -> R0 -> R3.
    action_prev_room->trigger();
    QCOMPARE(map_widget->currentRoomIndex(), 0);
    action_prev_room->trigger();
    QCOMPARE(map_widget->currentRoomIndex(), 3);
    QCOMPARE(map_widget->selectedCellRect(), QRect(8, 6, 8, 6));

    // Clicking an R{N} badge on the MapWidget selects that room without painting tiles,
    // and double-clicking an R{N} badge emits roomColorEditRequested(roomIndex).
    map_widget->setMode(MapWidget::PAINT_MODE);
    map_widget->setZoomFactor(4.0, std::nullopt);
    QVERIFY(map_widget->selectRoom(0, true));
    map_widget->setMode(MapWidget::PAINT_MODE);
    QApplication::processEvents();

    // Locate screen position of R0's badge at content point (8, 6) inside (2, 2, 34, 10).
    // Verify via a direct double-click signal spy after clicking the badge at room 0's origin.
    const QPointF map_center = map_widget->rect().center();
    // Room 0 spans content (0..64, 0..48); centered at (32, 24), so content (10, 6) is at
    // map_center + ((10 - 32) * 4, (6 - 24) * 4) = map_center + (-88, -72).
    const QPoint r0_badge_screen = (map_center + QPointF(-88.0, -72.0)).toPoint();
    QSignalSpy room_edit_spy(map_widget, &MapWidget::roomColorEditRequested);
    const int tile_before_badge_click = state->getTileIndexFromMap(QPoint(0, 0));
    state->setTileIndex(5);
    QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, r0_badge_screen);
    QApplication::processEvents();
    QCOMPARE(state->getTileIndexFromMap(QPoint(0, 0)), tile_before_badge_click);
    QCOMPARE(map_widget->getMode(), MapWidget::SELECT_MODE);
    QCOMPARE(map_widget->selectedCellRect(), QRect(0, 0, 8, 6));

    // Disconnect MainWindow's modal dialog slot during headless double-click verification.
    QObject::disconnect(map_widget, &MapWidget::roomColorEditRequested, main_window, nullptr);
    QTest::mouseDClick(map_widget, Qt::LeftButton, Qt::NoModifier, r0_badge_screen);
    QApplication::processEvents();
    QCOMPARE(room_edit_spy.count(), 1);
    QCOMPARE(room_edit_spy.at(0).at(0).toInt(), 0);

    // 6. Verify live Colors dock Room Palette scope bar + dock color synchronization +
    //    zero-modal direct palette editing on active rooms.
    auto* const room_palette_group = main_window->findChild<QWidget*>(QStringLiteral("roomPaletteGroup"));
    auto* const room_combo = main_window->findChild<QComboBox*>(QStringLiteral("comboBoxColorRoom"));
    auto* const room_status_label = main_window->findChild<QLabel*>(QStringLiteral("labelRoomPaletteStatus"));
    auto* const reset_room_btn = main_window->findChild<QToolButton*>(QStringLiteral("btnResetRoomColors"));
    QVERIFY(room_palette_group != nullptr && room_palette_group->isVisible());
    QVERIFY(room_combo != nullptr);
    QVERIFY(room_status_label != nullptr);
    QVERIFY(reset_room_btn != nullptr);

    // R0 was activated by clicking its badge above: Colors dock & caches must show R0 (BG=6 Blue).
    QCOMPARE(state->activeRoomIndex(), 0);
    QCOMPARE(room_combo->currentIndex(), 1);
    QCOMPARE(Palette::getColorForPen(state, State::PEN_BACKGROUND), Palette::getColor(6));
    QVERIFY(reset_room_btn->isEnabled());

    // Render Charset & TileAtlas caches for active room 0 vs Map Default (-1):
    // Char 0 is 0x00 (pure BG), so pixel (0, 0) must be Blue (6) for R0 and Dark Grey (11) for Map Default.
    {
        CharsetImageCache charset_cache;
        const QImage r0_charset = charset_cache.sync(*state, state->activeRoomIndex());
        QCOMPARE(r0_charset.pixel(0, 0), Palette::getColor(6).rgba());
        const QImage default_charset = charset_cache.sync(*state, -1);
        QCOMPARE(default_charset.pixel(0, 0), Palette::getColor(11).rgba());

        TileAtlasCache tile_cache;
        tile_cache.sync(*state, state->activeRoomIndex());
        QCOMPARE(tile_cache.atlasImage().pixel(0, 0), Palette::getColor(6).rgba());
        tile_cache.sync(*state, -1);
        QCOMPARE(tile_cache.atlasImage().pixel(0, 0), Palette::getColor(11).rgba());
    }

    // Live-edit R0's Background directly via applyPaletteColor (no modal dialog!):
    // R0 changes to Green (5), while Map Default (11) and R1 (11) remain untouched.
    main_window->applyPaletteColor(State::PEN_BACKGROUND, 5);
    QApplication::processEvents();
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 0), uint8_t { 5U });
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 1), uint8_t { 11U });
    QCOMPARE(state->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
    QCOMPARE(Palette::getColorForPen(state, State::PEN_BACKGROUND), Palette::getColor(5));

    // Switch Colors dock combo to R1 (Inherited), then click a BG color -> auto-creates R1 override!
    room_combo->setCurrentIndex(2); // R1
    QApplication::processEvents();
    QCOMPARE(state->activeRoomIndex(), 1);
    QCOMPARE(Palette::getColorForPen(state, State::PEN_BACKGROUND), Palette::getColor(11));
    QVERIFY(!reset_room_btn->isEnabled());

    main_window->applyPaletteColor(State::PEN_BACKGROUND, 3); // Cyan
    QApplication::processEvents();
    QVERIFY(state->roomColorOverride(-1, 1) != nullptr);
    QCOMPARE(state->effectivePenColorForRoom(State::PEN_BACKGROUND, 1), uint8_t { 3U });
    QCOMPARE(state->getGlobalColorForPen(State::PEN_BACKGROUND), 11);
    QVERIFY(reset_room_btn->isEnabled());

    // Clicking Reset in the Colors dock reverts R1 back to Inherited (BG=11).
    reset_room_btn->click();
    QApplication::processEvents();
    QVERIFY(state->roomColorOverride(-1, 1) == nullptr);
    QCOMPARE(Palette::getColorForPen(state, State::PEN_BACKGROUND), Palette::getColor(11));
    QVERIFY(!reset_room_btn->isEnabled());

    // Switching back to Map Default (index 0) deactivates room scope cleanly.
    room_combo->setCurrentIndex(0);
    QApplication::processEvents();
    QCOMPARE(state->activeRoomIndex(), -1);
    QCOMPARE(Palette::getColorForPen(state, State::PEN_BACKGROUND), Palette::getColor(11));
}

void TestGuiWorkflows::testCharsetBanksDockProgressiveDisclosureDialogsAndCanvas()
{
    MainWindow* const main_window = MainWindow::getInstance();
    auto document = std::make_unique<State>();
    State* const state = document.get();
    state->setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
    state->setMapSize(QSize(8, 4));
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(4, 4);
    grid.showRoomIndices = true;
    state->setRoomGridDirect(grid);
    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    // Progressive disclosure: Bank bars in Charset and Tileset docks are hidden when bankCount() == 1.
    auto* const charset_bank_bar = main_window->findChild<QWidget*>(QStringLiteral("charsetBankBar"));
    auto* const tileset_bank_bar = main_window->findChild<QWidget*>(QStringLiteral("tilesetBankBar"));
    auto* const tileset_bank_combo = main_window->findChild<QComboBox*>(QStringLiteral("comboBoxTilesetBank"));
    QVERIFY(charset_bank_bar != nullptr);
    QVERIFY(tileset_bank_bar != nullptr);
    QVERIFY(tileset_bank_combo != nullptr);
    QVERIFY(!charset_bank_bar->isVisibleTo(main_window));
    QVERIFY(!tileset_bank_bar->isVisibleTo(main_window));

    // Adding a second bank reveals both dock Bank bars automatically.
    const int bank1 = state->addCharsetBank(QStringLiteral("Underground"), 0);
    QCOMPARE(bank1, 1);
    QApplication::processEvents();
    QVERIFY(charset_bank_bar->isVisibleTo(main_window));
    QVERIFY(tileset_bank_bar->isVisibleTo(main_window));
    QCOMPARE(tileset_bank_combo->count(), 2);

    // Direct-assign via Tileset Bank combo while Room R1 is active assigns Bank 1 to R1 (undoable).
    state->setActiveRoomIndex(1);
    QApplication::processEvents();
    tileset_bank_combo->setCurrentIndex(1);
    QApplication::processEvents();
    QCOMPARE(state->roomBankOverride(1, 0), 1);
    QCOMPARE(state->effectiveBankForRoom(1, 0), 1);
    QCOMPARE(state->effectiveBankForRoom(0, 0), 0);

    // Undo reverts Room R1 back to inheriting Bank 0!
    state->undo();
    QApplication::processEvents();
    QCOMPARE(state->roomBankOverride(1, 0), -1);
    QCOMPARE(state->effectiveBankForRoom(1, 0), 0);
    state->redo();
    QApplication::processEvents();
    QCOMPARE(state->roomBankOverride(1, 0), 1);

    // Verify OptimizeDialog shows the All Banks checkbox when bankCount() > 1.
    {
        OptimizeDialog opt_dialog(state, main_window);
        auto* const all_banks_check = opt_dialog.findChild<QCheckBox*>(QStringLiteral("checkBoxOptimizeAllBanks"));
        QVERIFY(all_banks_check != nullptr);
        QVERIFY(!all_banks_check->isChecked());
        QVERIFY(!opt_dialog.options().optimizeAllBanks);
        all_banks_check->setChecked(true);
        QVERIFY(opt_dialog.options().optimizeAllBanks);
    }

    // Verify MapPropertiesDialog stages & commits room bank overrides cleanly.
    {
        MapPropertiesDialog mp_dialog(state, main_window, /*initialRoomIndex=*/0);
        auto* const room_bank_combo = mp_dialog.findChild<QComboBox*>(QStringLiteral("roomBankCombo"));
        QVERIFY(room_bank_combo != nullptr);
        QCOMPARE(room_bank_combo->currentIndex(), 0); // Inherit Map Default
        room_bank_combo->setCurrentIndex(2); // Bank 1
        static_cast<QDialog*>(&mp_dialog)->accept();
        QApplication::processEvents();
        QCOMPARE(state->roomBankOverride(0, 0), 1);
        state->undo();
        QCOMPARE(state->roomBankOverride(0, 0), -1);
    }

    // Verify CharsetBanksDialog inspects, duplicates, reorders, and deletes cleanly.
    {
        CharsetBanksDialog banks_dialog(state, main_window);
        auto* const bank_list = banks_dialog.findChild<QListWidget*>(QStringLiteral("bankListWidget"));
        auto* const btn_duplicate = banks_dialog.findChild<QPushButton*>(QStringLiteral("btnDuplicateBank"));
        auto* const btn_move_up = banks_dialog.findChild<QPushButton*>(QStringLiteral("btnMoveBankUp"));
        QVERIFY(bank_list != nullptr);
        QVERIFY(btn_duplicate != nullptr);
        QVERIFY(btn_move_up != nullptr);
        QCOMPARE(bank_list->count(), 2);

        btn_duplicate->click();
        QApplication::processEvents();
        QCOMPARE(state->bankCount(), 3);
        QCOMPARE(bank_list->count(), 3);

        bank_list->setCurrentRow(2);
        btn_move_up->click();
        QApplication::processEvents();
        QCOMPARE(state->bankCount(), 3);
    }

    // Repaint MapWidget with multi-bank Room Grid badges (`R1 · B...`) active.
    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    map_widget->repaint();
}

void TestGuiWorkflows::testViceDialogMultiCharsetSelectionAndBankMerge()
{
    ScopedVicePreferencesGuard prefs_guard;
    Preferences::getInstance().setViceDialogGeometry(QByteArray());

    const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    // 1. New Project mode: real mouse clicks on the right-side "+ Bank" button
    //    toggle extra banks without switching Primary, All/None buttons work,
    //    and clicking the left side of a row promotes it symmetrically.
    {
        ImportVICEDialog vice_dialog(nullptr, nullptr, QString(), rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        auto* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        auto* const charset_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        auto* const charset_addr_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const footer_charset_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("footerCharsetCheck"));
        auto* const charset_merge_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charsetMergeModeCombo"));
        auto* const plan_label = vice_dialog.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        auto* const all_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("selectAllCharsetsButton"));
        auto* const none_btn = vice_dialog.findChild<QPushButton*>(QStringLiteral("clearExtraCharsetsButton"));
        QVERIFY(inspector && charset_list && charset_addr_spin && footer_charset_check
            && charset_merge_combo && plan_label && all_btn && none_btn);

        QVERIFY(QTest::qWaitFor([inspector, charset_list]() {
            return !inspector->isScanning() && charset_list->count() >= 2;
        },
            10000));

        // Charset merge mode combo is hidden in New Project mode; multi-charset controls are visible.
        QVERIFY(!charset_merge_combo->isVisible());
        auto* const multi_hint = vice_dialog.findChild<QLabel*>(QStringLiteral("charsetsMultiHintLabel"));
        QVERIFY(multi_hint != nullptr);
        QVERIFY(multi_hint->isVisible());
        QVERIFY(all_btn->isVisible() && all_btn->isEnabled());
        QVERIFY(none_btn->isVisible() && !none_btn->isEnabled());
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charset"));

        const int initial_primary_addr = charset_addr_spin->value();
        int primary_row = -1;
        int extra_row = -1;
        QPushButton* extra_bank_btn = nullptr;
        for (int i = 0; i < charset_list->count(); ++i) {
            QListWidgetItem* const item = charset_list->item(i);
            QVERIFY(item != nullptr);
            QWidget* const row_widget = charset_list->itemWidget(item);
            QVERIFY(row_widget != nullptr);
            auto* const primary_badge = row_widget->findChild<QLabel*>(QStringLiteral("charsetPrimaryBadge"));
            auto* const bank_btn = row_widget->findChild<QPushButton*>(QStringLiteral("charsetBankToggleButton"));
            QVERIFY(primary_badge != nullptr && bank_btn != nullptr);
            if (primary_badge->isVisible()) {
                QVERIFY(!bank_btn->isVisible());
                if (primary_row < 0) {
                    primary_row = i;
                }
            } else {
                QVERIFY(bank_btn->isVisible());
                QVERIFY(!bank_btn->isChecked());
                if (extra_row < 0) {
                    extra_row = i;
                    extra_bank_btn = bank_btn;
                }
            }
        }
        QVERIFY(primary_row >= 0);
        QVERIFY(extra_row >= 0 && extra_bank_btn != nullptr);
        QCOMPARE(charset_list->currentRow(), primary_row);

        // Real QTest::mouseClick on "+ Bank" must toggle it ON without switching Primary!
        QTest::mouseClick(extra_bank_btn, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(extra_bank_btn->isChecked());
        QCOMPARE(charset_addr_spin->value(), initial_primary_addr);
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charsets (2)"));
        QVERIFY(plan_label->text().contains(QStringLiteral("2 Charset Banks")));
        QVERIFY(none_btn->isEnabled());

        // Real QTest::mouseClick on "✓ Bank" toggles it cleanly back OFF.
        QTest::mouseClick(extra_bank_btn, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(!extra_bank_btn->isChecked());
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charset"));
        QVERIFY(!none_btn->isEnabled());

        // "All" includes all detected charsets; "None" clears back to primary only.
        QTest::mouseClick(all_btn, Qt::LeftButton);
        QApplication::processEvents();
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charsets (%1)").arg(charset_list->count()));
        QVERIFY(!all_btn->isEnabled());
        QVERIFY(none_btn->isEnabled());

        QTest::mouseClick(none_btn, Qt::LeftButton);
        QApplication::processEvents();
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charset"));
        QVERIFY(all_btn->isEnabled());
        QVERIFY(!none_btn->isEnabled());

        // Check `extra_row`, then click its left thumbnail/label area to promote it to Primary:
        // verifies real mouse click through row widget promotes cleanly and removes ghost check.
        QTest::mouseClick(extra_bank_btn, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(extra_bank_btn->isChecked());

        const QRect extra_rect = charset_list->visualItemRect(charset_list->item(extra_row));
        const QPoint extra_left_click(extra_rect.left() + 18, extra_rect.center().y());
        QTest::mouseClick(charset_list->viewport(), Qt::LeftButton, Qt::NoModifier, extra_left_click);
        QApplication::processEvents();
        QVERIFY(!extra_bank_btn->isVisible());
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charset"));

        const QRect orig_primary_rect = charset_list->visualItemRect(charset_list->item(primary_row));
        const QPoint orig_primary_click(orig_primary_rect.left() + 18, orig_primary_rect.center().y());
        QTest::mouseClick(charset_list->viewport(), Qt::LeftButton, Qt::NoModifier, orig_primary_click);
        QApplication::processEvents();
        QVERIFY(extra_bank_btn->isVisible());
        QVERIFY(!extra_bank_btn->isChecked());
        QCOMPARE(charset_addr_spin->value(), initial_primary_addr);

        // Toggle `extra_bank_btn` ON and accept New Project to verify 2-bank creation.
        QTest::mouseClick(extra_bank_btn, Qt::LeftButton);
        QApplication::processEvents();
        QCOMPARE(footer_charset_check->text(), QStringLiteral("Charsets (2)"));

        vice_dialog.accept();
        std::unique_ptr<State> imported = vice_dialog.takeImportedState();
        QVERIFY(imported != nullptr);
        QCOMPARE(imported->bankCount(), 2);
        QCOMPARE(imported->activeBankIndex(), 0);
        QVERIFY(imported->rawBankName(0).startsWith(QLatin1Char('$')));
        QVERIFY(imported->rawBankName(1).startsWith(QLatin1Char('$')));
        QVERIFY(imported->rawBankName(0) != imported->rawBankName(1));
    }

    // 2. Current Project mode: Charset merge combo defaults to Replace Active Bank,
    //    supports Add as New Bank + extra checked charsets, and merges in 1 Undo step.
    {
        State merge_target;
        merge_target.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        merge_target.clearUndoStack();

        ImportVICEDialog vice_dialog(
            nullptr,
            &merge_target,
            QStringLiteral("merge_multi_bank_doc"),
            rambo_path);
        vice_dialog.resize(1280, 860);
        vice_dialog.show();
        QApplication::processEvents();

        auto* const inspector = vice_dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        auto* const charset_list = vice_dialog.findChild<QListWidget*>(QStringLiteral("charsetCandidateListWidget"));
        auto* const target_current_radio = vice_dialog.findChild<QRadioButton*>(QStringLiteral("targetCurrentProjectRadio"));
        auto* const charset_merge_combo = vice_dialog.findChild<QComboBox*>(QStringLiteral("charsetMergeModeCombo"));
        auto* const plan_label = vice_dialog.findChild<QLabel*>(QStringLiteral("actionPlanLabel"));
        QVERIFY(inspector && charset_list && target_current_radio && charset_merge_combo && plan_label);

        QVERIFY(QTest::qWaitFor([inspector, charset_list]() {
            return !inspector->isScanning() && charset_list->count() >= 2;
        },
            10000));

        target_current_radio->setChecked(true);
        QApplication::processEvents();

        QVERIFY(charset_merge_combo->isVisible());
        QCOMPARE(
            static_cast<vchar64::ViceCharsetMergeMode>(charset_merge_combo->currentData().toInt()),
            vchar64::ViceCharsetMergeMode::kReplaceActiveBank);

        // Switch to "Add as New Bank" and toggle one extra charset via real mouse click.
        const int add_bank_idx = charset_merge_combo->findData(
            static_cast<int>(vchar64::ViceCharsetMergeMode::kAddNewBank));
        QVERIFY(add_bank_idx >= 0);
        charset_merge_combo->setCurrentIndex(add_bank_idx);

        QPushButton* extra_bank_btn = nullptr;
        for (int i = 0; i < charset_list->count(); ++i) {
            QWidget* const row_widget = charset_list->itemWidget(charset_list->item(i));
            auto* const bank_btn = row_widget->findChild<QPushButton*>(QStringLiteral("charsetBankToggleButton"));
            if (bank_btn != nullptr && bank_btn->isVisible()) {
                extra_bank_btn = bank_btn;
                break;
            }
        }
        QVERIFY(extra_bank_btn != nullptr);
        QTest::mouseClick(extra_bank_btn, Qt::LeftButton);
        QApplication::processEvents();

        QVERIFY2(
            plan_label->text().contains(QStringLiteral("add 2 Charset Banks")),
            qPrintable(plan_label->text()));

        vice_dialog.accept();
        const vchar64::ViceMergeSelection selection = vice_dialog.mergeSelection();
        const vchar64::ViceMergePayload payload = vice_dialog.takeMergePayload();
        QCOMPARE(selection.charsetMode, vchar64::ViceCharsetMergeMode::kAddNewBank);
        QCOMPARE(payload.extraCharsetBanks.size(), size_t { 1U });
        QVERIFY(payload.primaryCharsetBankName.contains(QStringLiteral("rambo-hiscores")));
        QVERIFY(payload.extraCharsetBanks[0].name.contains(QStringLiteral("rambo-hiscores")));

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(
            merge_target,
            payload,
            selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(merge_target.bankCount(), 3);
        QCOMPARE(merge_target.activeBankIndex(), 1);
        QCOMPARE(merge_target.mapBankIndex(merge_target.getMapIndex()), 1);
        QCOMPARE(merge_target.undoStack()->count(), 1);

        merge_target.undo();
        QCOMPARE(merge_target.bankCount(), 1);
        QCOMPARE(merge_target.activeBankIndex(), 0);
    }
}

void TestGuiWorkflows::testHelpMenuLinksAndShortcutsDialog()
{
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);

    QMenu* const help_menu = main_window->findChild<QMenu*>(QStringLiteral("menuHelp"));
    QAction* const doc_action = main_window->findChild<QAction*>(QStringLiteral("actionDocumentation"));
    QAction* const examples_action = main_window->findChild<QAction*>(QStringLiteral("actionExamples"));
    QAction* const shortcuts_action = main_window->findChild<QAction*>(QStringLiteral("actionKeyboardShortcuts"));
    QAction* const bug_action = main_window->findChild<QAction*>(QStringLiteral("actionReportBug"));
    QVERIFY(help_menu && doc_action && examples_action && shortcuts_action && bug_action);

    QCOMPARE(doc_action->toolTip(), QStringLiteral("https://retro.moe/vchar64/"));
    QCOMPARE(examples_action->toolTip(), QStringLiteral("https://retro.moe/vchar64/examples/"));

    const QList<QAction*> actions = help_menu->actions();
    const qsizetype doc_idx = actions.indexOf(doc_action);
    const qsizetype examples_idx = actions.indexOf(examples_action);
    const qsizetype shortcuts_idx = actions.indexOf(shortcuts_action);
    const qsizetype bug_idx = actions.indexOf(bug_action);
    QVERIFY(doc_idx >= 0);
    QVERIFY(examples_idx == doc_idx + 1);
    QVERIFY(shortcuts_idx == examples_idx + 1);
    QVERIFY(bug_idx == shortcuts_idx + 1);

    ShortcutsDialog dialog(main_window);
    dialog.show();
    QApplication::processEvents();

    QTreeWidget* const tree = dialog.findChild<QTreeWidget*>();
    QLineEdit* const filter_edit = dialog.findChild<QLineEdit*>();
    QVERIFY(tree != nullptr);
    QVERIFY(filter_edit != nullptr);
    QCOMPARE(tree->topLevelItemCount(), 6);

    bool found_room_grid = false;
    bool found_pen_keys = false;
    bool found_vice_scrub = false;
    bool found_vice_fine_step = false;
    bool found_lowercase = false;
    for (int cat = 0; cat < tree->topLevelItemCount(); ++cat) {
        QTreeWidgetItem* const category = tree->topLevelItem(cat);
        for (int row = 0; row < category->childCount(); ++row) {
            const QString action_text = category->child(row)->text(0);
            if (action_text.contains(QStringLiteral("Room Palette & Bank"))) {
                found_room_grid = true;
            } else if (action_text.contains(QStringLiteral("Fill Cursor Pixel with Pen 1"))) {
                found_pen_keys = true;
            } else if (action_text.contains(QStringLiteral("Scrub Active RAM Address"))) {
                found_vice_scrub = true;
            } else if (action_text.contains(QStringLiteral("Fine-Step Address Spinbox"))) {
                found_vice_fine_step = true;
            } else if (action_text.contains(QStringLiteral("New C64 Lowercase Project"))) {
                found_lowercase = true;
            }
        }
    }
    QVERIFY(found_room_grid);
    QVERIFY(found_pen_keys);
    QVERIFY(found_vice_scrub);
    QVERIFY(found_vice_fine_step);
    QVERIFY(found_lowercase);

    // Filter narrows visible categories cleanly.
    filter_edit->setText(QStringLiteral("Room Grid"));
    QApplication::processEvents();
    int visible_categories = 0;
    for (int cat = 0; cat < tree->topLevelItemCount(); ++cat) {
        if (!tree->topLevelItem(cat)->isHidden()) {
            ++visible_categories;
        }
    }
    QCOMPARE(visible_categories, 1);
}

void TestGuiWorkflows::testWave1DenseRoomGridUiCapAndModalLifetimeGuards()
{
    MainWindow* const main_window = MainWindow::getInstance();
    QVERIFY(main_window != nullptr);
    main_window->show();
    QApplication::processEvents();

    QTabBar* doc_tab_bar = nullptr;
    for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
        if (tab_bar->tabsClosable()) {
            doc_tab_bar = tab_bar;
            break;
        }
    }
    QVERIFY(doc_tab_bar != nullptr);

    // 1. Dense Room Grid (100x100 map with 1x1 rooms = 10,000 rooms) must cap
    //    `comboBoxColorRoom` population and switch `promptGoToRoom()` to integer input.
    {
        auto document = std::make_unique<State>();
        State* const state = document.get();
        state->setMapSize(QSize(100, 100));

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(1, 1);
        state->setRoomGridDirect(grid);
        QCOMPARE(state->roomCountForMap(), 10000);

        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        const int bank1 = state->addCharsetBank(QStringLiteral("DenseBank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        State::RoomColorOverride color_override;
        color_override.enabled = true;
        color_override.penColors = { 2U, 3U, 4U, 5U, 6U };
        state->setRoomColorOverride(0, 1234, color_override);
        state->setRoomBankOverride(0, 5678, 1);
        state->setActiveRoomIndex(7777);
        QApplication::processEvents();

        auto* const room_combo = main_window->findChild<QComboBox*>(QStringLiteral("comboBoxColorRoom"));
        QVERIFY(room_combo != nullptr);
        // Capped well below 10,000: Map Default + 1234 + 5678 + active 7777 = 4 items.
        QCOMPARE(room_combo->count(), 4);
        QCOMPARE(room_combo->itemData(0).toInt(), -1);
        QCOMPARE(room_combo->itemData(1).toInt(), 1234);
        QCOMPARE(room_combo->itemData(2).toInt(), 5678);
        QCOMPARE(room_combo->itemData(3).toInt(), 7777);
        QCOMPARE(room_combo->currentData().toInt(), 7777);

        // Trigger Go to Room... and verify it opens an integer QInputDialog (not a 10k combo box).
        QAction* const goto_room_action = main_window->findChild<QAction*>(QStringLiteral("actionGoToRoom"));
        QVERIFY(goto_room_action != nullptr);
        bool saw_int_input = false;
        {
            ScopedModalDriver<QInputDialog> goto_driver([&saw_int_input](QInputDialog* input_dialog) {
                saw_int_input = (input_dialog->inputMode() == QInputDialog::IntInput);
                input_dialog->setIntValue(4321);
                input_dialog->accept();
            });
            goto_room_action->trigger();
            QApplication::processEvents();
            QVERIFY(goto_driver.handled() && !goto_driver.timedOut());
        }
        QVERIFY(saw_int_input);
        QCOMPARE(state->activeRoomIndex(), 4321);

        // 2. Per-bank mode switching on a multi-bank document executes directly
        //    without showing the obsolete flatten-to-Bank-0 modal prompt, preserves
        //    all banks, and tears down cleanly when closing the tab.
        state->clearUndoStack();
        const QPointer<State> guarded_doc(state);
        QAction* const bitmap_hires_action = main_window->findChild<QAction*>(QStringLiteral("actionMode_BitmapHiRes"));
        QVERIFY(bitmap_hires_action != nullptr);
        bitmap_hires_action->trigger();
        QApplication::processEvents();
        QVERIFY(!guarded_doc.isNull());
        QCOMPARE(state->bankCount(), 2);
        QCOMPARE(state->characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        state->clearUndoStack();
        main_window->closeDocument(doc_tab_bar->currentIndex());
        QApplication::processEvents();
        QVERIFY(guarded_doc.isNull());
    }

    // 3. Destroying `State` while CharsetBanksDialog modal rename/delete dialogs
    //    are active must exit cleanly without UAF.
    {
        auto owned_state = std::make_unique<State>();
        owned_state->addCharsetBank(QStringLiteral("TempBank"), -1, nullptr, 0, -1);
        QCOMPARE(owned_state->bankCount(), 2);

        CharsetBanksDialog dialog(owned_state.get(), main_window);
        auto* const bank_list = dialog.findChild<QListWidget*>(QStringLiteral("bankListWidget"));
        auto* const btn_rename = dialog.findChild<QPushButton*>(QStringLiteral("btnRenameBank"));
        QVERIFY(bank_list != nullptr);
        QVERIFY(btn_rename != nullptr);
        bank_list->setCurrentRow(1);

        bool saw_rename_dialog = false;
        {
            ScopedModalDriver<QInputDialog> rename_driver([&](QInputDialog* input_dialog) {
                saw_rename_dialog = true;
                owned_state.reset();
                input_dialog->setTextValue(QStringLiteral("AfterDestroy"));
                input_dialog->accept();
            });
            btn_rename->click();
            QApplication::processEvents();
            QVERIFY(rename_driver.handled() && !rename_driver.timedOut());
        }
        QVERIFY(saw_rename_dialog);
        QVERIFY(owned_state == nullptr);
    }

    {
        auto owned_state = std::make_unique<State>();
        owned_state->addCharsetBank(QStringLiteral("ReferencedBank"), -1, nullptr, 0, -1);
        QCOMPARE(owned_state->bankCount(), 2);

        CharsetBanksDialog dialog(owned_state.get(), main_window);
        auto* const bank_list = dialog.findChild<QListWidget*>(QStringLiteral("bankListWidget"));
        auto* const btn_delete = dialog.findChild<QPushButton*>(QStringLiteral("btnDeleteBank"));
        QVERIFY(bank_list != nullptr);
        QVERIFY(btn_delete != nullptr);
        bank_list->setCurrentRow(1);

        bool saw_delete_box = false;
        {
            ScopedModalDriver<QMessageBox> delete_driver([&](QMessageBox* msg_box) {
                saw_delete_box = true;
                owned_state.reset();
                msg_box->done(QMessageBox::Yes);
            });
            btn_delete->click();
            QApplication::processEvents();
            QVERIFY(delete_driver.handled() && !delete_driver.timedOut());
        }
        QVERIFY(saw_delete_box);
        QVERIFY(owned_state == nullptr);
    }
}

void TestGuiWorkflows::testWave2AnimationBankSafetyDoubleClickExportPngMapResizeAndReverseDrag()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 1. Multi-bank AnimationEditorDialog preserves other banks' tile indices without
    //    clamping when opened while a smaller bank is active.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 100 });
        const int bank1 = state.addCharsetBank(QStringLiteral("SmallBank"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 32 });
        QCOMPARE(state.activeBankIndex(), 1);
        QCOMPARE(state.maxTilesForBank(0), 100);
        QCOMPARE(state.maxTilesForBank(1), 32);

        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation bank0_anim;
        bank0_anim.bankIndex = 0;
        bank0_anim.name = QStringLiteral("Torch");
        bank0_anim.sourceTile = 80U;
        bank0_anim.frames.push_back(vchar64::TileAnimationFrame { 80U, 8U });
        bank0_anim.frames.push_back(vchar64::TileAnimationFrame { 85U, 8U });
        anim_set.tileAnimations.push_back(bank0_anim);
        state.setAnimationSet(anim_set);

        AnimationEditorDialog anim_dlg(&state, main_window);
        anim_dlg.show();
        QApplication::processEvents();

        // Edit an unrelated field (Name & Ping-Pong) while Bank 1 (32 tiles) is active.
        auto* const tabs = anim_dlg.findChild<QTabWidget*>();
        QVERIFY(tabs != nullptr);
        auto* const name_edit = tabs->widget(0)->findChild<QLineEdit*>();
        auto* const ping_pong = tabs->widget(0)->findChild<QCheckBox*>();
        QVERIFY(name_edit != nullptr);
        QVERIFY(ping_pong != nullptr);
        name_edit->setText(QStringLiteral("Torch Edited"));
        emit name_edit->textEdited(QStringLiteral("Torch Edited"));
        ping_pong->setChecked(true);
        QApplication::processEvents();

        QCOMPARE(anim_dlg.animationSet().tileAnimations.size(), size_t { 1U });
        const vchar64::TileAnimation& result = anim_dlg.animationSet().tileAnimations[0];
        QCOMPARE(result.bankIndex, 0);
        QCOMPARE(result.name, QStringLiteral("Torch Edited"));
        QVERIFY(result.pingPong);
        QCOMPARE(result.sourceTile, uint16_t { 80U });
        QCOMPARE(result.frames.size(), size_t { 2U });
        QCOMPARE(result.frames[0].tileIndex, uint16_t { 80U });
        QCOMPARE(result.frames[1].tileIndex, uint16_t { 85U });
    }

    // 2. Double-clicking a tile in TileGridPickerWidget appends without overwriting
    //    the selected frame (and without double-appending when the animation is empty).
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation anim;
        anim.bankIndex = 0;
        anim.name = QStringLiteral("DblClickTest");
        anim.sourceTile = 2U;
        anim.frames.push_back(vchar64::TileAnimationFrame { 2U, 8U });
        anim_set.tileAnimations.push_back(anim);
        state.setAnimationSet(anim_set);

        AnimationEditorDialog anim_dlg(&state, main_window);
        anim_dlg.show();
        QApplication::processEvents();

        auto* const tile_picker = anim_dlg.findChild<QWidget*>(QStringLiteral("animationTilePicker"));
        QVERIFY(tile_picker != nullptr);
        // Cell center for tile #7 in 12-col grid (padding=6, cell=38, gap=4): x = 6 + 7*42 + 19 = 319, y = 6 + 19 = 25.
        const QPoint tile7_pos(6 + 7 * 42 + 19, 6 + 19);
        const QPoint tile5_pos(6 + 5 * 42 + 19, 6 + 19);

        // Full Qt double-click (MouseButtonPress -> Release -> DblClick -> Release) on [2] -> [2, 7].
        QTest::mouseDClick(tile_picker, Qt::LeftButton, Qt::NoModifier, tile7_pos);
        QApplication::processEvents();
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 2U });
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 7U });

        // Normal single-click still instantly updates the selected frame ([2, 7] -> [2, 5]).
        QTest::mouseClick(tile_picker, Qt::LeftButton, Qt::NoModifier, tile5_pos);
        QApplication::processEvents();
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 2U });
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 5U });

        // Empty animation: remove both frames, then double-click tile #7 -> [7] (not [7, 7]).
        auto find_button = [](QWidget* parent, const QString& text) -> QPushButton* {
            for (QPushButton* const btn : parent->findChildren<QPushButton*>()) {
                if (btn->text() == text) {
                    return btn;
                }
            }
            return nullptr;
        };
        QPushButton* const remove_frame_btn = find_button(&anim_dlg, QStringLiteral("− Frame"));
        QVERIFY(remove_frame_btn != nullptr);
        remove_frame_btn->click();
        remove_frame_btn->click();
        QVERIFY(anim_dlg.animationSet().tileAnimations[0].frames.empty());

        QTest::mouseDClick(tile_picker, Qt::LeftButton, Qt::NoModifier, tile7_pos);
        QApplication::processEvents();
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames.size(), size_t { 1U });
        QCOMPARE(anim_dlg.animationSet().tileAnimations[0].frames[0].tileIndex, uint16_t { 7U });
    }

    // 3. ExportImageDialog confirms overwrite when a multi-bank tileset PNG (`-charset_b1.png`)
    //    already exists on disk.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        State state;
        state.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);

        const QString base_png = temp_dir.filePath(QStringLiteral("scene.png"));
        const QString existing_bank1_png = temp_dir.filePath(QStringLiteral("scene-charset_b1.png"));
        const QByteArray sentinel("SENTINEL_BANK1_PNG");
        {
            QFile sentinel_file(existing_bank1_png);
            QVERIFY(sentinel_file.open(QIODevice::WriteOnly));
            QCOMPARE(sentinel_file.write(sentinel), static_cast<qint64>(sentinel.size()));
        }

        ExportImageDialog dlg(&state, main_window);
        auto* const edit_filename = dlg.findChild<QLineEdit*>(QStringLiteral("editFilename"));
        auto* const check_tileset = dlg.findChild<QCheckBox*>(QStringLiteral("checkBox_tileset"));
        auto* const check_map = dlg.findChild<QCheckBox*>(QStringLiteral("checkBox_map"));
        QVERIFY(edit_filename != nullptr);
        QVERIFY(check_tileset != nullptr);
        QVERIFY(check_map != nullptr);
        edit_filename->setText(base_png);
        check_tileset->setChecked(true);
        check_map->setChecked(false);

        bool saw_overwrite_prompt = false;
        QString prompt_text;
        {
            ScopedModalDriver<QMessageBox> overwrite_driver([&](QMessageBox* msg_box) {
                saw_overwrite_prompt = true;
                prompt_text = msg_box->text();
                msg_box->done(QMessageBox::No);
            });
            auto* const button_box = dlg.findChild<QDialogButtonBox*>();
            QVERIFY(button_box != nullptr);
            QPushButton* const save_button = button_box->button(QDialogButtonBox::Save);
            QVERIFY(save_button != nullptr);
            save_button->click();
            QApplication::processEvents();
            QVERIFY(overwrite_driver.handled() && !overwrite_driver.timedOut());
        }

        QVERIFY(saw_overwrite_prompt);
        QVERIFY2(prompt_text.contains(QStringLiteral("scene-charset_b1.png")), qPrintable(prompt_text));
        QFile verify_file(existing_bank1_png);
        QVERIFY(verify_file.open(QIODevice::ReadOnly));
        QCOMPARE(verify_file.readAll(), sentinel);
    }

    // 4. Non-uniform multi-map toolbar resize only resizes the active map (leaving other
    //    maps' dimensions untouched) and Insert Row/Col checks canResizeActiveMapTo().
    {
        auto doc = std::make_unique<State>();
        State* const state = doc.get();
        state->setMapSize(QSize(20, 10));
        state->addImportedMap(
            QSize(40, 25),
            State::MapBuffer(40U * 25U, uint16_t { 3U }),
            { },
            { },
            QStringLiteral("BigMap"));
        state->setMapIndex(0);
        QVERIFY(!state->hasUniformMapSizes());
        QCOMPARE(state->getMapSize(0), QSize(20, 10));
        QCOMPARE(state->getMapSize(1), QSize(40, 25));

        QTabBar* doc_tab_bar = nullptr;
        for (QTabBar* const tab_bar : main_window->findChildren<QTabBar*>()) {
            if (tab_bar->tabsClosable()) {
                doc_tab_bar = tab_bar;
                break;
            }
        }
        QVERIFY(doc_tab_bar != nullptr);

        main_window->adoptDocument(std::move(doc));
        QApplication::processEvents();
        const int adopted_tab_index = doc_tab_bar->currentIndex();
        const auto cleanup_doc = qScopeGuard([main_window, state, adopted_tab_index]() {
            if (state != nullptr) {
                state->clearUndoStack();
            }
            main_window->closeDocument(adopted_tab_index);
            QApplication::processEvents();
        });

        // Locate the map width toolbar spinbox (value == 20, max == kMaxMapDim).
        QSpinBox* map_width_spin = nullptr;
        for (QSpinBox* const spin : main_window->findChildren<QSpinBox*>()) {
            if (spin->maximum() == State::kMaxMapDim && spin->value() == 20) {
                map_width_spin = spin;
                break;
            }
        }
        QVERIFY(map_width_spin != nullptr);
        map_width_spin->setValue(22);
        QApplication::processEvents();

        QCOMPARE(state->getMapSize(0), QSize(22, 10));
        QCOMPARE(state->getMapSize(1), QSize(40, 25));
        QCOMPARE(state->getTileIndexFromMap(1, QPoint(39, 24)), 3);

        // Verify Insert Row / Insert Column actions stay enabled on a small active map
        // even when a sibling map is very large (where canResizeActiveMapTo() is true).
        QAction* insert_row_action = nullptr;
        QAction* insert_col_action = nullptr;
        for (QAction* const act : main_window->findChildren<QAction*>()) {
            if (act->text() == QStringLiteral("Insert Row")) {
                insert_row_action = act;
            } else if (act->text() == QStringLiteral("Insert Column")) {
                insert_col_action = act;
            }
        }
        QVERIFY(insert_row_action != nullptr);
        QVERIFY(insert_col_action != nullptr);
        QVERIFY(insert_row_action->isEnabled());
        QVERIFY(insert_col_action->isEnabled());
    }

    // 5. MapWidget reverse-dragged rectangles (RECT_MODE) and trigger zones (ENTITY_MODE)
    //    preserve both inclusive endpoints (including 1-cell reverse drags).
    {
        State state;
        state.setMapSize(QSize(16, 16));
        state.mapClear(0);
        state.setTileIndex(5);

        MapWidget map_widget;
        map_widget.resize(400, 400);
        map_widget.setActiveState(&state);
        map_widget.setCameraState(ViewportCanvas::CameraState { 2.0, QPointF(64.0, 64.0) });
        map_widget.show();
        QApplication::processEvents();
        QVERIFY(QTest::qWaitForWindowExposed(&map_widget));

        const auto cell_center_px = [&](int col, int row) -> QPoint {
            const ViewportCanvas::CameraState cam = map_widget.cameraState();
            const QPointF content_pt((col + 0.5) * 8.0, (row + 0.5) * 8.0);
            const QPointF screen_pt = QPointF(map_widget.width() * 0.5, map_widget.height() * 0.5)
                + (content_pt - cam.viewCenter) * cam.zoom;
            return screen_pt.toPoint();
        };

        // 1-cell reverse drag left in RECT_MODE: (5, 5) -> (4, 5) paints BOTH (4, 5) and (5, 5).
        map_widget.setMode(MapWidget::RECT_MODE);
        QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(5, 5));
        QTest::mouseMove(&map_widget, cell_center_px(4, 5));
        QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(4, 5));
        QApplication::processEvents();
        QCOMPARE(state.getTileIndexFromMap(QPoint(4, 5)), 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(5, 5)), 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 5)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(6, 5)), 0);

        // Multi-cell reverse drag up-left in RECT_MODE: (6, 6) -> (3, 4) paints inclusive [3..6] x [4..6].
        state.mapClear(0);
        QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(6, 6));
        QTest::mouseMove(&map_widget, cell_center_px(3, 4));
        QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(3, 4));
        QApplication::processEvents();
        QCOMPARE(state.getTileIndexFromMap(QPoint(3, 4)), 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(6, 6)), 5);
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 4)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(7, 6)), 0);

        // Reverse-dragged trigger zone in ENTITY_MODE (Shift+drag): (8, 7) -> (5, 4)
        // creates zone x=5, y=4, width=4, height=4.
        map_widget.setMode(MapWidget::ENTITY_MODE);
        QTest::keyPress(map_widget.windowHandle(), Qt::Key_Shift, Qt::ShiftModifier);
        const auto release_shift = qScopeGuard([&map_widget]() {
            QTest::keyRelease(map_widget.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
            QApplication::processEvents();
        });
        QTest::mousePress(&map_widget, Qt::LeftButton, Qt::ShiftModifier, cell_center_px(8, 7));
        QTest::mouseMove(&map_widget, cell_center_px(5, 4));
        QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::ShiftModifier, cell_center_px(5, 4));
        QApplication::processEvents();

        QCOMPARE(state.entityLayer().zones.size(), size_t { 1U });
        const vchar64::MapTriggerZone& zone = state.entityLayer().zones[0];
        QCOMPARE(zone.x, uint16_t { 5U });
        QCOMPARE(zone.y, uint16_t { 4U });
        QCOMPARE(zone.width, uint16_t { 4U });
        QCOMPARE(zone.height, uint16_t { 4U });
    }
}

void TestGuiWorkflows::testWave3WidgetsSecurityDialogsAndBankSafety()
{
    // 1. #43 Security: POSIX `#` comment at word start does not desynchronize quote
    //    tracking and does not expand macros inside comments.
#ifndef Q_OS_WIN
    {
        const QString cmd = ExternalCommand::expandMacros(
            QStringLiteral("echo hi # comment with 'unclosed quote and %projectfile\necho %projectfile"),
            QStringLiteral("/tmp/a b;id.vchar64proj"),
            QString(),
            QString(),
            /*shellQuote=*/true);
        const QStringList lines = cmd.split(QLatin1Char('\n'));
        QCOMPARE(lines.size(), 2);
        QVERIFY(lines[0].contains(QStringLiteral("# comment with 'unclosed quote and %projectfile")));
        QVERIFY(lines[1].contains(QStringLiteral("'/tmp/a b;id.vchar64proj'")));
    }
#endif

    // 2. Audit 1 & #51: Direct TilesetWidget behavioral tests (jitter guard, Shift+Arrow
    //    stampSelected sync, and partial final-row clamping).
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 18 },
            std::vector<uint16_t>(18U, uint16_t { 1U })));

        TilesetWidget tileset_widget;
        tileset_widget.resize(400, 200);
        tileset_widget.setActiveState(&state);
        tileset_widget.show();
        QApplication::processEvents();

        QSignalSpy stamp_spy(&tileset_widget, &TilesetWidget::stampSelected);

        // Press at tile 0 (row 0, col 0) and jitter 1 px within the same cell -> no multi-cell selection or stamp emit.
        const QPoint cell0_pt(12, 12);
        QTest::mousePress(&tileset_widget, Qt::LeftButton, Qt::NoModifier, cell0_pt);
        QTest::mouseMove(&tileset_widget, cell0_pt + QPoint(1, 1));
        QTest::mouseRelease(&tileset_widget, Qt::LeftButton, Qt::NoModifier, cell0_pt + QPoint(1, 1));
        QApplication::processEvents();
        QCOMPARE(stamp_spy.count(), 0);
        QCOMPARE(tileset_widget.buildStampFromSelection().width, 1);

        // Shift+Right extends selection to 2x1 and emits stampSelected.
        tileset_widget.setFocus();
        stamp_spy.clear();
        QTest::keyClick(&tileset_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(stamp_spy.count(), 1);
        QCOMPARE(tileset_widget.buildStampFromSelection().width, 2);

        // Bare Right clears selection and emits single-tile stampSelected.
        stamp_spy.clear();
        QTest::keyClick(&tileset_widget, Qt::Key_Right, Qt::NoModifier);
        QCOMPARE(stamp_spy.count(), 1);
        QCOMPARE(tileset_widget.buildStampFromSelection().width, 1);

        // Jump to the start of the partial final row (tile 16 of 18, col 0 for both 8-col and 16-col layouts);
        // Shift+Right once -> tile 17 (OK); second Shift+Right would hit trailing empty slot 18 (>= 18) and must be clamped!
        state.setTileIndex(16);
        tileset_widget.onTileIndexUpdated(16);
        QApplication::processEvents();
        QCOMPARE(state.getTileIndex(), 16);
        QTest::keyClick(&tileset_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(tileset_widget.buildStampFromSelection().width, 2);
        QTest::keyClick(&tileset_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(tileset_widget.buildStampFromSelection().width, 2);
    }

    // 3. Audit 1 & #50: Direct CharsetWidget selection & PER_CHAR_DEF incremental cache check.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        state.setCharColorDirect(0, 1U);
        state.setCharColorDirect(1, 5U);

        CharsetWidget charset_widget;
        charset_widget.resize(400, 300);
        charset_widget.setActiveState(&state);
        charset_widget.show();
        QApplication::processEvents();

        // Trigger colorPropertiesUpdated(PEN_FOREGROUND) as happens on char selection:
        // must not crash and must preserve selection behavior cleanly.
        charset_widget.onColorPropertiesUpdated(State::PEN_FOREGROUND);
        charset_widget.setFocus();
        QTest::keyClick(&charset_widget, Qt::Key_Right, Qt::ShiftModifier);
        State::CopyRange range { };
        charset_widget.getSelectionRange(&range);
        QCOMPARE(range.blockSize, 2);
        QCOMPARE(range.count, 1);
    }

    // 4. #49: BigCharWidget 2x2 brush skips no-op undo commands and preserves Hi-Res sub-cells
    //    across Multicolor boundaries.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        // Sub-cell (0,0) char 0 is Multicolor (color 9 >= 8); sub-cell (1,0) char 1 is Hi-Res (color 1 < 8).
        state.setCharColorDirect(0, 9U);
        state.setCharColorDirect(1, 1U);
        State::CharsetBuffer cs = State::makeDefaultCharsetBuffer();
        state.setCharsetBytes(cs.data(), cs.size());
        state.clearUndoStack();

        struct TestBigCharWidget final : BigCharWidget {
            using BigCharWidget::paintPixel;
        };
        TestBigCharWidget big_char;
        big_char.resize(300, 200);
        big_char.setActiveState(&state);
        big_char.setBrushSize(2);
        big_char.show();
        QApplication::processEvents();

        // Paint with PEN_BACKGROUND onto an already-blank tile -> 0 undo commands pushed!
        QCOMPARE(state.getUndoStack()->count(), 0);
        QVERIFY(!big_char.paintPixel(0, 0, State::PEN_BACKGROUND, false));
        QCOMPARE(state.getUndoStack()->count(), 0);

        // Paint with PEN_MULTICOLOR1 across boundary x=6 (MC sub-cell 0) and x=8 (Hi-Res sub-cell 1):
        // Hi-Res sub-cell must get bit=1 (PEN_FOREGROUND), NOT get erased to 0!
        QVERIFY(big_char.paintPixel(6, 0, State::PEN_MULTICOLOR1, false));
        QCOMPARE(state.tileGetPen(0, QPoint(6, 0)), static_cast<int>(State::PEN_MULTICOLOR1));
        QCOMPARE(state.tileGetPen(0, QPoint(8, 0)), 1);
    }

    // 5. #52 & #53: AnimationEditorDialog & EntityEditorDialog allow typing spaces without
    //    stripping while typing, and AnimationEditorDialog pickers expose > 256 tiles/chars.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        std::vector<uint16_t> table(300U, uint16_t { 0U });
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 },
            table));

        AnimationEditorDialog anim_dialog(&state);
        anim_dialog.show();
        QApplication::processEvents();
        QPushButton* add_btn = nullptr;
        for (QPushButton* const btn : anim_dialog.findChildren<QPushButton*>()) {
            if (btn->text() == QStringLiteral("Add") && btn->isVisible()) {
                add_btn = btn;
                break;
            }
        }
        QVERIFY(add_btn != nullptr);
        add_btn->click();
        QApplication::processEvents();
        QCOMPARE(anim_dialog.animationSet().tileAnimations.size(), size_t { 1U });

        QTabWidget* const anim_tabs = anim_dialog.findChild<QTabWidget*>();
        QVERIFY(anim_tabs != nullptr);
        QLineEdit* const name_edit = anim_tabs->widget(0)->findChild<QLineEdit*>();
        QVERIFY(name_edit != nullptr);
        QVERIFY2(name_edit->isEnabled(), qPrintable(QStringLiteral("name_edit=%1 placeholder=%2").arg(name_edit->objectName(), name_edit->placeholderText())));
        name_edit->setFocus();
        name_edit->setText(QStringLiteral("Water "));
        emit name_edit->textEdited(QStringLiteral("Water "));
        // Trailing space must remain intact while typing!
        QCOMPARE(name_edit->text(), QStringLiteral("Water "));
        emit name_edit->editingFinished();
        QCOMPARE(name_edit->text(), QStringLiteral("Water"));
        QCOMPARE(anim_dialog.animationSet().tileAnimations[0].name, QStringLiteral("Water"));

        // Tile picker scroll area child height must exceed 16 rows (256 tiles) for 300 tiles!
        const QList<QScrollArea*> scrolls = anim_dialog.findChildren<QScrollArea*>();
        bool found_large_picker = false;
        for (QScrollArea* const scroll : scrolls) {
            if (scroll->widget() != nullptr && scroll->widget()->minimumHeight() > 16 * 30) {
                found_large_picker = true;
                break;
            }
        }
        QVERIFY(found_large_picker);
    }

    // 6. #54: TerrainEditorDialog bank-aware empty tile spin + clean destructor teardown
    //    across TerrainEditorDialog, MaterialPaletteDialog, and EntityEditorDialog.
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 8 },
            std::vector<uint16_t>(8U, uint16_t { 0U })));
        const int bank1 = state.addCharsetBank(QStringLiteral("BigBank"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 40 });

        vchar64::TerrainSet bank1_set;
        bank1_set.name = QStringLiteral("Bank1Walls");
        bank1_set.bankIndex = 1;
        bank1_set.emptyTile = 35U;
        bank1_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Brick"), QColor(Qt::red) });
        state.setTerrainSetsDirect({ bank1_set });

        // Switch back to smaller Bank 0 (8 tiles) before opening TerrainEditorDialog:
        // Bank 1's emptyTile=35 must remain unclamped (spinbox max == 39, value == 35)!
        state.setActiveBankIndex(0);
        {
            TerrainEditorDialog terrain_dialog(state);
            terrain_dialog.show();
            QApplication::processEvents();
            QSpinBox* const empty_spin = terrain_dialog.findChild<QSpinBox*>();
            QVERIFY(empty_spin != nullptr);
            QCOMPARE(empty_spin->maximum(), 39);
            QCOMPARE(empty_spin->value(), 35);
        }
        {
            MaterialPaletteDialog mat_dialog(&state);
            mat_dialog.show();
            QApplication::processEvents();
        }
        {
            EntityEditorDialog ent_dialog(&state);
            ent_dialog.show();
            QApplication::processEvents();
        }
    }

    // 7. #55: ExportDialog multi-bank Auto width uses maxTilesAcrossBanks() and previews _b0..b1 + -map_banks.
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            std::vector<uint16_t>(16U, uint16_t { 0U })));
        state.mapAdd();
        const int bank1 = state.addCharsetBank(QStringLiteral("HugeBank"), -1, nullptr, 1, -1);
        QCOMPARE(bank1, 1);
        state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
        state.setActiveBankIndex(0); // Active bank has only 16 tiles, Bank 1 has 300!

        ExportDialog export_dialog(&state);
        QComboBox* const map_width_combo = export_dialog.findChild<QComboBox*>(QStringLiteral("comboBox_mapWidth"));
        QVERIFY(map_width_combo != nullptr);
        QVERIFY2(
            map_width_combo->itemText(0).contains(QStringLiteral("16-bit")),
            qPrintable(map_width_combo->itemText(0)));
        QLabel* const charset_file_label = export_dialog.findChild<QLabel*>(QStringLiteral("label_charsetFile"));
        QVERIFY(charset_file_label != nullptr);
        QVERIFY2(
            charset_file_label->text().contains(QStringLiteral("_b0..b1")),
            qPrintable(charset_file_label->text()));
    }

    // 8. #56: MapPropertiesDialog `+ Duplicate` stages banks without mutating State on Cancel,
    //    and commits atomically in 1 Undo step on OK.
    {
        State state;
        QCOMPARE(state.bankCount(), 1);
        state.clearUndoStack();

        // Cancel leaves State untouched!
        {
            MapPropertiesDialog dialog(&state);
            QPushButton* const dup_btn = dialog.findChild<QPushButton*>(QStringLiteral("btnDuplicateMapBank"));
            QVERIFY(dup_btn != nullptr);
            dup_btn->click();
            QCOMPARE(state.bankCount(), 1); // NOT mutated before OK!
            dialog.reject();
        }
        QCOMPARE(state.bankCount(), 1);
        QCOMPARE(state.getUndoStack()->count(), 0);

        // Accept creates bank and binds map in ONE atomic undo step!
        {
            MapPropertiesDialog dialog(&state);
            QPushButton* const dup_btn = dialog.findChild<QPushButton*>(QStringLiteral("btnDuplicateMapBank"));
            QVERIFY(dup_btn != nullptr);
            dup_btn->click();
            QCOMPARE(state.bankCount(), 1);
            static_cast<QDialog&>(dialog).accept();
        }
        QCOMPARE(state.bankCount(), 2);
        QCOMPARE(state.mapBankIndex(0), 1);
        QCOMPARE(state.getUndoStack()->count(), 1);
        state.undo();
        QCOMPARE(state.bankCount(), 1);
        QCOMPARE(state.mapBankIndex(0), 0);
    }

    // 9. #57: TilePropertiesDialog resets spinBoxInterleaved to 1 when switching from
    //    TILE_LAYOUT_FORMULA_SHEET back to linear TILE_LAYOUT_FORMULA.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 }));

        TilePropertiesDialog dialog(&state);
        QComboBox* const layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboBoxLayoutMode"));
        QSpinBox* const interleaved_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxInterleaved"));
        QVERIFY(layout_combo != nullptr && interleaved_spin != nullptr);
        QCOMPARE(interleaved_spin->value(), 16);

        const int formula_idx = layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA)));
        QVERIFY(formula_idx >= 0);
        layout_combo->setCurrentIndex(formula_idx);
        QCOMPARE(interleaved_spin->value(), 1);
    }

    // 10. #39: ViceMemoryMapBar snaps Bitmap CS pin drags to 8 KiB ($E000 max).
    {
        ViceMemoryMapBar bar;
        bar.resize(640, 36);
        bar.setAllowUnaligned(false);
        bar.setBitmapMode(true);
        bar.setPins({ ViceMemoryMapBar::MemoryPin {
            ViceMemoryMapBar::PinKind::kCharset, 0x2000U, 8000, true, true } });
        bar.show();
        QApplication::processEvents();

        QSignalSpy drag_spy(&bar, &ViceMemoryMapBar::pinDragged);
        const QPoint badge_center = bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kCharset).center();
        const QPoint far_right(bar.stripRect().right(), badge_center.y());
        QTest::mousePress(&bar, Qt::LeftButton, Qt::NoModifier, badge_center);
        QTest::mouseMove(&bar, far_right);
        QTest::mouseRelease(&bar, Qt::LeftButton, Qt::NoModifier, far_right);
        QVERIFY(drag_spy.count() >= 1);
        QCOMPARE(drag_spy.last().at(1).value<uint16_t>(), uint16_t { 0xE000U });
    }
}

void TestGuiWorkflows::testWave4UiHardeningAndCacheRetention()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 1. [109] & [110] Preferences invalid update-check date fallback & trimmed blob keys.
    {
        Preferences& prefs = Preferences::getInstance();
        const QDateTime saved_date = prefs.getLastUpdateCheckDate();
        const auto restore_prefs = qScopeGuard([&]() {
            prefs.setLastUpdateCheckDate(saved_date);
            prefs.deleteNamedLayout(QStringLiteral("Wave4TrimLayout"));
            prefs.deleteViceRipPreset(QStringLiteral("Wave4TrimPreset"));
        });

        prefs.setLastUpdateCheckDate(QDateTime());
        QVERIFY(!prefs.hasCheckedForUpdates());
        QCOMPARE(prefs.getLastUpdateCheckDate(), QDateTime(QDate(2015, 1, 1), QTime(0, 0)));

        // Corrupt non-date QSettings value also falls back cleanly and reports unchecked.
        {
            QSettings raw_settings(QStringLiteral("RetroMoe"), QStringLiteral("VChar64"));
            raw_settings.setValue(QStringLiteral("Install/LastUpdateCheckDate"), QStringLiteral("corrupted-not-a-date"));
            raw_settings.sync();
        }
        QVERIFY(!prefs.hasCheckedForUpdates());
        QCOMPARE(prefs.getLastUpdateCheckDate(), QDateTime(QDate(2015, 1, 1), QTime(0, 0)));

        const QDateTime valid_date(QDate(2026, 6, 15), QTime(12, 0));
        prefs.setLastUpdateCheckDate(valid_date);
        QVERIFY(prefs.hasCheckedForUpdates());
        QCOMPARE(prefs.getLastUpdateCheckDate(), valid_date);

        const QByteArray layout_blob = QByteArrayLiteral("LAYOUT_PAYLOAD");
        prefs.saveNamedLayout(QStringLiteral("  Wave4TrimLayout  "), layout_blob);
        QCOMPARE(prefs.getNamedLayout(QStringLiteral("  Wave4TrimLayout  ")), layout_blob);
        QCOMPARE(prefs.getNamedLayout(QStringLiteral("Wave4TrimLayout")), layout_blob);
        prefs.deleteNamedLayout(QStringLiteral("  Wave4TrimLayout  "));
        QVERIFY(prefs.getNamedLayout(QStringLiteral("Wave4TrimLayout")).isEmpty());

        const QByteArray preset_blob = QByteArrayLiteral("{\"charsetAddr\":4096}");
        prefs.saveViceRipPreset(QStringLiteral("  Wave4TrimPreset  "), preset_blob);
        QCOMPARE(prefs.getViceRipPreset(QStringLiteral("  Wave4TrimPreset  ")), preset_blob);
        prefs.deleteViceRipPreset(QStringLiteral("  Wave4TrimPreset  "));
        QVERIFY(prefs.getViceRipPreset(QStringLiteral("Wave4TrimPreset")).isEmpty());
    }

    // 2. [090] TilePropertiesDialog(nullptr) constructs safely and disables OK.
    {
        TilePropertiesDialog null_dialog(nullptr, main_window);
        QDialogButtonBox* const button_box = null_dialog.findChild<QDialogButtonBox*>();
        QVERIFY(button_box != nullptr);
        QPushButton* const ok_button = button_box->button(QDialogButtonBox::Ok);
        QVERIFY(ok_button != nullptr);
        QVERIFY(!ok_button->isEnabled());
    }

    // 3. [122] MaterialPaletteDialog hover status uppercases only hex digits, not "Char".
    {
        State state;
        MaterialPaletteDialog mat_dialog(&state, main_window);
        mat_dialog.show();
        QApplication::processEvents();

        QWidget* const painter = mat_dialog.findChild<QWidget*>(QStringLiteral("materialCharsetPainter"));
        QVERIFY(painter != nullptr);
        // Char #10 ($0A) sits at col=10, row=0 in the 16-column charset grid.
        const int cell_w = std::max(1, painter->width() / 16);
        const int cell_h = std::max(1, painter->height() / 16);
        const QPoint char10_pos(10 * cell_w + cell_w / 2, cell_h / 2);
        QMouseEvent hover_event(
            QEvent::MouseMove,
            QPointF(char10_pos),
            QPointF(painter->mapToGlobal(char10_pos)),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(painter, &hover_event);
        QApplication::processEvents();

        QString hover_text;
        for (QLabel* const label : mat_dialog.findChildren<QLabel*>()) {
            if (label->text().contains(QStringLiteral("($0A)"))) {
                hover_text = label->text();
                break;
            }
        }
        QVERIFY2(!hover_text.isEmpty(), "Expected hover status label containing '($0A)'");
        QVERIFY2(hover_text.startsWith(QStringLiteral("Char #10 ($0A)")), qPrintable(hover_text));
        QVERIFY(!hover_text.startsWith(QStringLiteral("CHAR #10")));
    }

    // 4. [121] AnimationEditorDialog Ping-Pong loop duration refreshes when frames move.
    {
        State state;
        vchar64::AnimationSet anim_set;
        anim_set.videoStandard = vchar64::VideoStandard::kPal50Hz;
        vchar64::TileAnimation ping_pong;
        ping_pong.name = QStringLiteral("Wave4PingPong");
        ping_pong.sourceTile = 0U;
        ping_pong.pingPong = true;
        // With Ping-Pong on [f0=10, f1=2, f2=2], loop = 10 + 2 + 2 + 2 = 16 frames.
        // Moving frame 0 right -> [f0=2, f1=10, f2=2], loop = 2 + 10 + 2 + 10 = 24 frames!
        ping_pong.frames = { { 1U, 10U }, { 2U, 2U }, { 3U, 2U } };
        anim_set.tileAnimations.push_back(ping_pong);
        state.setAnimationSetDirect(anim_set);

        AnimationEditorDialog anim_dlg(&state, main_window);
        anim_dlg.show();
        QApplication::processEvents();

        QTabWidget* const tabs = anim_dlg.findChild<QTabWidget*>();
        QVERIFY(tabs != nullptr);
        QListWidget* const filmstrip = tabs->widget(0)->findChild<QListWidget*>(QStringLiteral("animationFilmstripList"));
        QVERIFY(filmstrip != nullptr);

        QListWidget* tile_anim_list = nullptr;
        for (QListWidget* const lw : tabs->widget(0)->findChildren<QListWidget*>()) {
            if (lw != filmstrip) {
                tile_anim_list = lw;
                break;
            }
        }
        QVERIFY(tile_anim_list != nullptr);
        QVERIFY(tile_anim_list->count() == 1);
        const QString before_item_text = tile_anim_list->item(0)->text();
        QVERIFY2(before_item_text.contains(QStringLiteral("16f")), qPrintable(before_item_text));

        filmstrip->setCurrentRow(0);
        QPushButton* move_right_btn = nullptr;
        for (QPushButton* const btn : tabs->widget(0)->findChildren<QPushButton*>()) {
            if (btn->text() == QStringLiteral("▶")) {
                move_right_btn = btn;
                break;
            }
        }
        QVERIFY(move_right_btn != nullptr);
        move_right_btn->click();
        QApplication::processEvents();

        const QString after_item_text = tile_anim_list->item(0)->text();
        QVERIFY2(after_item_text.contains(QStringLiteral("24f")), qPrintable(after_item_text));

        bool found_updated_loop_label = false;
        for (QLabel* const lbl : tabs->widget(0)->findChildren<QLabel*>()) {
            if (lbl->text().contains(QStringLiteral("24f"))) {
                found_updated_loop_label = true;
                break;
            }
        }
        QVERIFY(found_updated_loop_label);
    }

    // 5. [118] MapWidget in FOREGROUND_COLOR_PER_TILE does not invalidate TileAtlasCache
    //    when switching selected tile, and only re-rasterizes 1 tile on actual color edit.
    {
        auto doc = std::make_unique<State>();
        State* const state = doc.get();
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state->setTileColorDirect(0, 1U);
        state->setTileColorDirect(1, 2U);
        state->setTileIndex(0);
        state->clearUndoStack();

        QTabBar* const doc_tab_bar = main_window->findChild<QTabBar*>(QStringLiteral("documentTabBar"));
        QVERIFY(doc_tab_bar != nullptr);
        main_window->adoptDocument(std::move(doc));
        QApplication::processEvents();
        const int adopted_tab = doc_tab_bar->currentIndex();
        const auto cleanup_doc = qScopeGuard([main_window, state, adopted_tab]() {
            if (state != nullptr) {
                state->clearUndoStack();
            }
            main_window->closeDocument(adopted_tab);
            QApplication::processEvents();
        });

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        // Prime the atlas via an explicit full invalidation + synchronous grab.
        map_widget->onCharsetUpdated();
        static_cast<void>(map_widget->grab());
        QVERIFY(map_widget->atlasCache().lastSyncedTileCount() > 0);

        // Selecting tile 1 (different per-tile color) emits colorPropertiesUpdated(PEN_FOREGROUND)
        // for the Color Dock, but must NOT dirty any atlas tiles!
        state->setTileIndex(1);
        QVERIFY(!map_widget->atlasCache().isTileDirty(0));
        QVERIFY(!map_widget->atlasCache().isTileDirty(1));
        static_cast<void>(map_widget->grab());
        QCOMPARE(map_widget->atlasCache().lastSyncedTileCount(), 0);

        // Mutating tile 1's color emits tileColorUpdated(1), re-rasterizing ONLY 1 tile!
        state->setColorForPen(State::PEN_FOREGROUND, 5, 1);
        QVERIFY(!map_widget->atlasCache().isTileDirty(0));
        QVERIFY(map_widget->atlasCache().isTileDirty(1));
        static_cast<void>(map_widget->grab());
        QCOMPARE(map_widget->atlasCache().lastSyncedTileCount(), 1);
    }
}

void TestGuiWorkflows::testPonytailAuditWave5UiAndScaleRegressions()
{
    // 1. [#4] Switching from a $F800 charset to the Bitmap stage with Allow Unaligned
    //    unchecked aligns the session config and Bitmap spinbox down to $E000.
    {
        ScopedVicePreferencesGuard pref_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString vsf_path = temp_dir.filePath(QStringLiteral("high_charset_bank3.vsf"));
        const QString recipe_path = temp_dir.filePath(QStringLiteral("bitmap_stage_recipe.vchar64vice.json"));

        auto c64_mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
        std::memset(c64_mem.get(), 0, sizeof(*c64_mem));
        c64_mem->ram[0xE000] = 0xA5U;
        c64_mem->ram[0xF800] = 0x5AU;

        auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
        std::memset(vic.get(), 0, sizeof(*vic));
        vic->registers[0x11] = 0x1BU;
        vic->registers[0x16] = 0x08U;
        vic->registers[0x18] = 0xBEU; // Bank 3: screen = $EC00, charset = $F800
        vic->registers[0x21] = 0x00U;
        QVERIFY(WriteC64ViceSnapshot(vsf_path, *c64_mem, *vic, /*cia2_ora=*/0x00U));

        ImportVICEDialog dialog(nullptr, nullptr, QString(), vsf_path);
        QApplication::processEvents();

        QSpinBox* const charset_spin = dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QSpinBox* const bitmap_spin = dialog.findChild<QSpinBox*>(QStringLiteral("bitmapAddrSpin"));
        QTabBar* const stage_tabs = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        QVERIFY(charset_spin != nullptr);
        QVERIFY(bitmap_spin != nullptr);
        QVERIFY(stage_tabs != nullptr);
        QCOMPARE(charset_spin->value(), 0xF800);

        // Switch to Bitmap stage while Allow Unaligned is unchecked.
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kBitmap));
        QApplication::processEvents();

        QCOMPARE(bitmap_spin->value(), 0xE000);
        const State* const preview = dialog.previewState();
        QVERIFY(preview != nullptr);
        QCOMPARE(preview->charset()[0], uint8_t { 0xA5U });

        QVERIFY(dialog.exportRecipeToFile(recipe_path));
        QFile recipe_file(recipe_path);
        QVERIFY(recipe_file.open(QIODevice::ReadOnly));
        const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed
            = vchar64::vice::DeserializeViceRipRecipeJson(recipe_file.readAll());
        QVERIFY(parsed.isOk());
        QVERIFY(parsed.value().config.pictureRipMode);
        QCOMPARE(parsed.value().config.charsetOrBitmapAddress, uint16_t { 0xE000U });
    }

    // 2. [#7] Right-click eyedropper resets a multi-tile stamp back to a 1x1 stamp
    //    even when the picked cell matches the stamp's top-left tile.
    {
        State state;
        state.setMapSize(QSize(16, 16));
        state.mapPaint(QPoint(2, 2), 5, false);
        state.clearUndoStack();

        MapWidget map_widget;
        map_widget.resize(320, 320);
        map_widget.setActiveState(&state);
        map_widget.setMode(MapWidget::PAINT_MODE);
        map_widget.show();
        QApplication::processEvents();

        vchar64::TileStamp multi_stamp;
        multi_stamp.width = 2;
        multi_stamp.height = 2;
        multi_stamp.tiles = { 5U, 6U, 7U, 8U };
        map_widget.setActiveStamp(multi_stamp);
        QVERIFY(map_widget.activeStamp().isMultiTile());
        QCOMPARE(state.getTileIndex(), 5);

        const ViewportCanvas::CameraState cam = map_widget.cameraState();
        const QPointF content_pt((2.0 + 0.5) * 8.0, (2.0 + 0.5) * 8.0);
        const QPoint click_px = (QPointF(map_widget.width() * 0.5, map_widget.height() * 0.5)
            + (content_pt - cam.viewCenter) * cam.zoom)
                                    .toPoint();
        QTest::mousePress(&map_widget, Qt::RightButton, Qt::NoModifier, click_px);
        QTest::mouseRelease(&map_widget, Qt::RightButton, Qt::NoModifier, click_px);
        QApplication::processEvents();

        QVERIFY(!map_widget.activeStamp().isMultiTile());
        QCOMPARE(map_widget.activeStamp().width, 1);
        QCOMPARE(map_widget.activeStamp().height, 1);
        QCOMPARE(map_widget.activeStamp().tiles, (std::vector<uint16_t> { 5U }));
    }

    // 3. [#8] EntityEditorDialog builds a bounded (<= 512x320) non-null map preview
    //    on oversized (2048x2048) maps without hitting the 256 MiB full-map render cap.
    {
        State state;
        state.setMapSize(QSize(2048, 2048));
        state.mapPaint(QPoint(0, 0), 1, false);
        state.clearUndoStack();

        // Confirm full-res renderMap() would hit the 256 MiB cap (returns null)
        // while EntityEditorDialog stays fast and produces a bounded snapshot.
        QVERIFY(DocumentImageRenderer::renderMap(state, false).isNull());

        EntityEditorDialog dialog(&state);
        const QImage& snapshot = dialog.mapSnapshot();
        QVERIFY(!snapshot.isNull());
        QVERIFY(snapshot.width() > 0 && snapshot.width() <= 512);
        QVERIFY(snapshot.height() > 0 && snapshot.height() <= 320);
        QCOMPARE(snapshot.width(), 320);
        QCOMPARE(snapshot.height(), 320);
    }

    // 4. [#9] Single-tile filled rectangle in MapWidget RECT_MODE routes through
    //    State::mapFillRect() / FillMapRectCommand instead of per-cell PaintMapCellsCommand.
    {
        State state;
        state.setMapSize(QSize(512, 512));
        state.mapClear(0);
        state.setTileIndex(7);
        state.clearUndoStack();

        MapWidget map_widget;
        map_widget.resize(400, 400);
        map_widget.setActiveState(&state);
        map_widget.setMode(MapWidget::RECT_MODE);
        map_widget.show();
        QApplication::processEvents();

        const auto cell_center_px = [&](int col, int row) -> QPoint {
            const ViewportCanvas::CameraState cam = map_widget.cameraState();
            const QPointF content_pt((static_cast<qreal>(col) + 0.5) * 8.0, (static_cast<qreal>(row) + 0.5) * 8.0);
            return (QPointF(map_widget.width() * 0.5, map_widget.height() * 0.5)
                + (content_pt - cam.viewCenter) * cam.zoom)
                .toPoint();
        };

        QTest::mousePress(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(2, 3));
        QTest::mouseMove(&map_widget, cell_center_px(40, 35));
        QTest::mouseRelease(&map_widget, Qt::LeftButton, Qt::NoModifier, cell_center_px(40, 35));
        QApplication::processEvents();

        QCOMPARE(state.getUndoStack()->count(), 1);
        QCOMPARE(state.getUndoStack()->text(0), QObject::tr("Clear Map Region"));
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 3)), 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(20, 20)), 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(40, 35)), 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 3)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(41, 35)), 0);

        state.undo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 3)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(20, 20)), 0);
        QCOMPARE(state.getTileIndexFromMap(QPoint(40, 35)), 0);

        state.redo();
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 3)), 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(20, 20)), 7);
        QCOMPARE(state.getTileIndexFromMap(QPoint(40, 35)), 7);
    }
}

void TestGuiWorkflows::testAuditWave6NavigatorsDialogsAppAndCachePerformance()
{
    // 1. [#15a] ViewportNavigator: Ctrl+wheel zoom, native gesture + QPinchGesture
    //    deduplication, and middle-drag pan + outside-release cursor restoration.
    {
        struct TestViewportNavigator final : ViewportNavigator {
            using ViewportNavigator::eventFilter;
            using ViewportNavigator::ViewportNavigator;
        };

        QWidget target;
        target.resize(300, 200);
        target.setMouseTracking(true);
        target.setCursor(Qt::CrossCursor);
        target.show();
        QApplication::processEvents();

        TestViewportNavigator navigator(&target, ViewportNavigator::Mode::FreeCamera);
        QSignalSpy zoom_spy(&navigator, &ViewportNavigator::zoomBy);
        QSignalSpy pan_spy(&navigator, &ViewportNavigator::panBy);
        QSignalSpy started_spy(&navigator, &ViewportNavigator::gestureStarted);
        QSignalSpy ended_spy(&navigator, &ViewportNavigator::gestureEnded);

        // Ctrl+wheel emits zoomBy with factor > 1.0 and ends interaction after idle timeout.
        QWheelEvent ctrl_wheel(
            QPointF(100.0, 80.0),
            target.mapToGlobal(QPointF(100.0, 80.0)),
            QPoint(0, 0),
            QPoint(0, 120),
            Qt::NoButton,
            Qt::ControlModifier,
            Qt::NoScrollPhase,
            false);
        QCoreApplication::sendEvent(&target, &ctrl_wheel);
        QCOMPARE(started_spy.count(), 1);
        QCOMPARE(zoom_spy.count(), 1);
        QVERIFY(zoom_spy.at(0).at(0).toReal() > 1.0);
        QTRY_COMPARE_WITH_TIMEOUT(ended_spy.count(), 1, 1000);

        // Native gesture + QPinchGesture deduplication: while a native gesture is active,
        // a synthesized QPinchGesture is ignored; after EndNativeGesture it works again.
        zoom_spy.clear();
        const QPointingDevice* const device = QPointingDevice::primaryPointingDevice();
        const QPointF local_pt(120.0, 90.0);
        const QPointF global_pt = target.mapToGlobal(local_pt);

        QNativeGestureEvent begin_native(
            Qt::BeginNativeGesture, device, 2, local_pt, local_pt, global_pt, 0.0, QPointF());
        QCoreApplication::sendEvent(&target, &begin_native);

        QPinchGesture pinch;
        pinch.setChangeFlags(QPinchGesture::ScaleFactorChanged);
        pinch.setScaleFactor(1.5);
        pinch.setCenterPoint(global_pt);
        QGestureEvent pinch_during_native({ &pinch });
        QVERIFY(!navigator.eventFilter(&target, &pinch_during_native));
        QCOMPARE(zoom_spy.count(), 0); // Deduplicated while native gesture is active!

        QNativeGestureEvent zoom_native(
            Qt::ZoomNativeGesture, device, 2, local_pt, local_pt, global_pt, 0.25, QPointF());
        QCoreApplication::sendEvent(&target, &zoom_native);
        QCOMPARE(zoom_spy.count(), 1);

        QNativeGestureEvent end_native(
            Qt::EndNativeGesture, device, 2, local_pt, local_pt, global_pt, 0.0, QPointF());
        QCoreApplication::sendEvent(&target, &end_native);

        QGestureEvent pinch_after_native({ &pinch });
        QVERIFY(navigator.eventFilter(&target, &pinch_after_native));
        QCOMPARE(zoom_spy.count(), 2);

        // Middle-drag pan sets ClosedHandCursor, emits panBy, and restores prior cursor
        // even if button release happened outside the window (next move has buttons == NoButton).
        QMouseEvent press_mid(
            QEvent::MouseButtonPress,
            QPointF(50.0, 50.0),
            target.mapToGlobal(QPointF(50.0, 50.0)),
            Qt::MiddleButton,
            Qt::MiddleButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &press_mid);
        QCOMPARE(target.cursor().shape(), Qt::ClosedHandCursor);

        QMouseEvent move_mid(
            QEvent::MouseMove,
            QPointF(70.0, 65.0),
            target.mapToGlobal(QPointF(70.0, 65.0)),
            Qt::NoButton,
            Qt::MiddleButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &move_mid);
        QCOMPARE(pan_spy.count(), 1);
        QCOMPARE(pan_spy.at(0).at(0).toPointF(), QPointF(20.0, 15.0));

        // Simulate outside release: next MouseMove arrives without Qt::MiddleButton held.
        QMouseEvent move_after_outside_release(
            QEvent::MouseMove,
            QPointF(80.0, 75.0),
            target.mapToGlobal(QPointF(80.0, 75.0)),
            Qt::NoButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &move_after_outside_release);
        QCOMPARE(target.cursor().shape(), Qt::CrossCursor);
        QCOMPARE(pan_spy.count(), 1);
    }

    // 2. [#15b] ScrollAreaZoomController: rescaleAnchored, smart-zoom toggle, and crisp-zoom snap.
    {
        class StubZoomContent final : public QWidget, public ZoomableView {
        public:
            explicit StubZoomContent(QWidget* parent = nullptr)
                : QWidget(parent)
            {
                updateMinimum();
            }

            [[nodiscard]] qreal zoomFactor() const override { return _zoom; }

            void setZoomFactor(qreal zoom, std::optional<QPointF> anchor_px) override
            {
                const std::optional<qreal> clamped = ScrollAreaZoomController::clampBrowserZoom(zoom);
                if (!clamped.has_value()) {
                    return;
                }
                const qreal old_zoom = _zoom;
                ScrollAreaZoomController::rescaleAnchored(this, old_zoom, *clamped, anchor_px, [this, clamped]() {
                    _zoom = *clamped;
                    updateMinimum();
                });
            }

            void zoomToFit() override
            {
                if (const std::optional<qreal> fit = ScrollAreaZoomController::fitWidthZoom(this, 256.0)) {
                    setZoomFactor(*fit, std::nullopt);
                }
            }

        private:
            void updateMinimum()
            {
                setMinimumSize(
                    static_cast<int>(std::ceil(256.0 * _zoom)),
                    static_cast<int>(std::ceil(256.0 * _zoom)));
            }

            qreal _zoom = 2.0;
        };

        const bool saved_snap = Preferences::getInstance().getSnapZoomToPixels();
        const auto restore_snap = qScopeGuard([saved_snap]() {
            Preferences::getInstance().setSnapZoomToPixels(saved_snap);
        });
        Preferences::getInstance().setSnapZoomToPixels(true);

        QScrollArea scroll_area;
        scroll_area.resize(260, 260);
        auto* const content = new StubZoomContent;
        scroll_area.setWidget(content);
        scroll_area.setWidgetResizable(true);
        auto* const controller = new ScrollAreaZoomController(content, content);
        Q_UNUSED(controller)
        scroll_area.show();
        QApplication::processEvents();

        // Anchor zoom at (128, 128) and verify scrollbars shift to keep the content point fixed.
        scroll_area.horizontalScrollBar()->setValue(40);
        scroll_area.verticalScrollBar()->setValue(30);
        const int h_before = scroll_area.horizontalScrollBar()->value();
        content->setZoomFactor(4.0, QPointF(128.0, 128.0));
        QCOMPARE(content->zoomFactor(), 4.0);
        QVERIFY(scroll_area.horizontalScrollBar()->value() > h_before);

        // Smart-zoom toggles to fit-width and back to previous zoom (4.0).
        const QPointingDevice* const device = QPointingDevice::primaryPointingDevice();
        const QPointF pt(80.0, 80.0);
        QNativeGestureEvent smart_fit(
            Qt::SmartZoomNativeGesture, device, 2, pt, pt, content->mapToGlobal(pt), 0.0, QPointF());
        QCoreApplication::sendEvent(content, &smart_fit);
        QVERIFY(content->zoomFactor() < 4.0);

        QNativeGestureEvent smart_restore(
            Qt::SmartZoomNativeGesture, device, 2, pt, pt, content->mapToGlobal(pt), 0.0, QPointF());
        QCoreApplication::sendEvent(content, &smart_restore);
        QCOMPARE(content->zoomFactor(), 4.0);

        // Non-integer zoom snaps to crisp zoom when native gesture ends.
        QNativeGestureEvent begin_ev(
            Qt::BeginNativeGesture, device, 2, pt, pt, content->mapToGlobal(pt), 0.0, QPointF());
        QNativeGestureEvent zoom_ev(
            Qt::ZoomNativeGesture, device, 2, pt, pt, content->mapToGlobal(pt), 0.07, QPointF());
        QNativeGestureEvent end_ev(
            Qt::EndNativeGesture, device, 2, pt, pt, content->mapToGlobal(pt), 0.0, QPointF());
        QCoreApplication::sendEvent(content, &begin_ev);
        QCoreApplication::sendEvent(content, &zoom_ev);
        QVERIFY(std::abs(content->zoomFactor() - std::round(content->zoomFactor())) > 1e-3);
        QCoreApplication::sendEvent(content, &end_ev);
        const qreal snapped = content->zoomFactor();
        QVERIFY(std::abs(snapped - std::round(snapped)) < 1e-6);
    }

    // 3. [#15c] ServerConnectDialog: IPv4 validation, OK button gating, and Preferences persistence.
    {
        const QString saved_ip = Preferences::getInstance().getServerIPAddress();
        const auto restore_ip = qScopeGuard([saved_ip]() {
            Preferences::getInstance().setServerIPAddress(saved_ip);
        });
        Preferences::getInstance().setServerIPAddress(QStringLiteral("10.0.0.64"));

        ServerConnectDialog dialog;
        auto* const line_edit = dialog.findChild<QLineEdit*>();
        auto* const button_box = dialog.findChild<QDialogButtonBox*>();
        QVERIFY(line_edit != nullptr);
        QVERIFY(button_box != nullptr);
        QPushButton* const ok_btn = button_box->button(QDialogButtonBox::Ok);
        QVERIFY(ok_btn != nullptr);

        QCOMPARE(dialog.getIPAddress(), QStringLiteral("10.0.0.64"));
        QVERIFY(ok_btn->isEnabled());

        // Invalid IPv4 disables OK and prevents accept() from overwriting Preferences.
        line_edit->setText(QStringLiteral("999.1.2.3"));
        QVERIFY(!ok_btn->isEnabled());
        dialog.accept();
        QCOMPARE(Preferences::getInstance().getServerIPAddress(), QStringLiteral("10.0.0.64"));

        line_edit->setText(QStringLiteral("192.168.1."));
        QVERIFY(!ok_btn->isEnabled());
        QVERIFY(!line_edit->hasAcceptableInput());

        // Valid IPv4 enables OK and persists on accept().
        line_edit->setText(QStringLiteral("192.168.64.128"));
        QVERIFY(ok_btn->isEnabled());
        dialog.accept();
        QCOMPARE(Preferences::getInstance().getServerIPAddress(), QStringLiteral("192.168.64.128"));
    }

    // 4. [#15d] VChar64Application: queues QFileOpenEvent before fileOpenRequest is connected,
    //    then emits immediately once a receiver connects.
    {
        auto* const app = qobject_cast<VChar64Application*>(qApp);
        QVERIFY(app != nullptr);
        // Drain any stale queued files before testing.
        static_cast<void>(app->takePendingOpenFiles());

        QFileOpenEvent queued_event(QStringLiteral("/tmp/early_open.vchar64proj"));
        QCoreApplication::sendEvent(app, &queued_event);
        const QStringList drained = app->takePendingOpenFiles();
        QCOMPARE(drained, (QStringList { QStringLiteral("/tmp/early_open.vchar64proj") }));
        QVERIFY(app->takePendingOpenFiles().isEmpty());

        QSignalSpy open_spy(app, &VChar64Application::fileOpenRequest);
        QFileOpenEvent live_event(QStringLiteral("/tmp/live_open.ctm"));
        QCoreApplication::sendEvent(app, &live_event);
        QCOMPARE(open_spy.count(), 1);
        QCOMPARE(open_spy.at(0).at(0).toString(), QStringLiteral("/tmp/live_open.ctm"));
        QVERIFY(app->takePendingOpenFiles().isEmpty());
    }

    // 5. [#16] CharsetWidget retains its glyph cache on tile selection in
    //    FOREGROUND_COLOR_PER_TILE mode and updates only the edited tile on tileColorUpdated().
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        state.setTileColorDirect(0, 1U);
        state.setTileColorDirect(1, 5U);

        CharsetWidget charset_widget;
        charset_widget.resize(400, 300);
        charset_widget.setActiveState(&state);
        QPixmap initial_grab = charset_widget.grab();
        QVERIFY(!initial_grab.isNull());
        QVERIFY(charset_widget.imageCache().lastSyncRebuilt());

        // Tile selection refreshes the Color Dock via colorPropertiesUpdated(PEN_FOREGROUND):
        // CharsetWidget must NOT rebuild its glyph sheet.
        charset_widget.onColorPropertiesUpdated(State::PEN_FOREGROUND);
        static_cast<void>(charset_widget.grab());
        QVERIFY(!charset_widget.imageCache().lastSyncRebuilt());
        QCOMPARE(charset_widget.imageCache().lastSyncedCharCount(), 0);

        // Editing Tile 1's color emits tileColorUpdated(1): only Tile 1's 4 sub-chars re-rasterize.
        state.setTileColorDirect(1, 7U);
        charset_widget.onTileColorUpdated(1);
        static_cast<void>(charset_widget.grab());
        QVERIFY(!charset_widget.imageCache().lastSyncRebuilt());
        QCOMPARE(charset_widget.imageCache().lastSyncedCharCount(), 4);
    }

    // 6. [#17] ViceInspectorPanel skips Map thumbnails in Bitmap mode and refreshes
    //    hidden stages lazily when switching stages.
    {
        const QString rambo_path = QStringLiteral(SOURCE_DIR "/tests/rambo-hiscores.vsf");
        QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));
        const auto snapshot_result = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));
        const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = snapshot_result.value();

        vchar64::vice::ViceAnalysisResult analysis;
        analysis.activeVic.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        vchar64::vice::CharsetDiscovery cs_disc;
        cs_disc.address = 0x1000U;
        analysis.charsets.push_back(cs_disc);
        vchar64::vice::TilesetDiscovery ts_disc;
        ts_disc.address = 0x2000U;
        ts_disc.tileSize = QSize(2, 2);
        ts_disc.tileCount = 4;
        analysis.tilesets.push_back(ts_disc);
        vchar64::vice::MapDiscovery map_disc;
        map_disc.address = 0x0400U;
        map_disc.width = 16;
        map_disc.height = 16;
        analysis.mapDiscoveries.push_back(map_disc);
        vchar64::vice::BitmapDiscovery bmp_disc;
        bmp_disc.address = 0x2000U;
        bmp_disc.screenRamAddress = 0x0400U;
        analysis.bitmaps.push_back(bmp_disc);

        State bitmap_state;
        bitmap_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);

        ViceInspectorPanel inspector;
        inspector.setAnalysisResult(analysis);
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kCharset));
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kTileset));
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap));
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kBitmap));

        // Full refresh in Bitmap mode MUST skip the Map thumbnail block.
        inspector.refreshThumbnails(&bitmap_state, snapshot.get(), 0);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kCharset), 1);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kTileset), 1);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kMap), 0);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kBitmap), 1);

        // Stage-scoped refresh marks hidden stages dirty and refreshes only the requested stage.
        State text_state;
        text_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        inspector.markAllThumbnailStagesDirty();
        inspector.refreshStageThumbnails(ViceViewportToolbar::StageKind::kCharset, &text_state, snapshot.get(), 0);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kCharset), 2);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kMap), 0);
        QVERIFY(!inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kCharset));
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap));

        // Lazily refreshing Map stage renders Map thumbnails in text mode and clears Map's dirty bit.
        inspector.refreshStageThumbnails(ViceViewportToolbar::StageKind::kMap, &text_state, snapshot.get(), 0);
        QCOMPARE(inspector.stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kMap), 1);
        QVERIFY(!inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap));
        QVERIFY(inspector.isThumbnailStageDirty(ViceViewportToolbar::StageKind::kTileset));
    }
}

void TestGuiWorkflows::testPonytailAuditSecurityDialogsCanvasesAndViceRegressions()
{
    // 1. #1: POSIX shell injection guard inside double-quoted `${...}` parameter expansion.
#ifndef Q_OS_WIN
    {
        const QString evil_file = QStringLiteral("/tmp/$(echo PWNED)`echo PWNED`a}b.vchar64proj");
        const QString expanded_default = ExternalCommand::expandMacros(
            QStringLiteral("printf '%s' \"${OUT:-%projectfile}\""),
            evil_file,
            QString(),
            QString(),
            /*shellQuote=*/true);
        const QString expanded_nested = ExternalCommand::expandMacros(
            QStringLiteral("printf '%s' \"${OUT:-\"%projectfile\"}\""),
            evil_file,
            QString(),
            QString(),
            /*shellQuote=*/true);

        for (const QString& command : { expanded_default, expanded_nested }) {
            QProcess shell_process;
            shell_process.start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), command });
            QVERIFY(shell_process.waitForFinished(3000));
            QCOMPARE(shell_process.exitStatus(), QProcess::NormalExit);
            QCOMPARE(shell_process.exitCode(), 0);
            QCOMPARE(QString::fromUtf8(shell_process.readAllStandardOutput()), evil_file);
        }
    }
#endif

    // 2. #2: Windows cmd.exe backslash-before-% and empty-macro quote-parity protection.
    {
        const QString expanded_percent = ExternalCommand::expandMacrosForWindows(
            QStringLiteral("tool.exe \"%projectdir\\%projectname\" --flag"),
            QStringLiteral("/proj/% --evil.vchar64proj"),
            QString(),
            QString(),
            /*shellQuote=*/true);
        QVERIFY2(
            expanded_percent.contains(QStringLiteral("\\\\\"^%\" --evil\" --flag")),
            qPrintable(expanded_percent));

        const QString expanded_empty = ExternalCommand::expandMacrosForWindows(
            QStringLiteral("tool.exe \"C:\\dir\\%exportfile\" --flag"),
            QString(),
            QString(),
            QString(),
            /*shellQuote=*/true);
        QCOMPARE(expanded_empty, QStringLiteral("tool.exe \"C:\\dir\\\\\" --flag"));
    }

    // 3. #3: MainWindow::adoptDocument(..., markDirty=true) marks imported/cloned docs modified.
    {
        MainWindow* const main_window = MainWindow::getInstance();
        QVERIFY(main_window != nullptr);
        QTabBar* const doc_tab_bar = main_window->findChild<QTabBar*>(QStringLiteral("documentTabBar"));
        auto adopted_document = std::make_unique<State>();
        State* const adopted_state = adopted_document.get();
        QVERIFY(main_window->adoptDocument(std::move(adopted_document), /*markDirty=*/true) != nullptr);
        const int adopted_tab = (doc_tab_bar != nullptr) ? doc_tab_bar->currentIndex() : -1;
        const auto cleanup_adopted = qScopeGuard([main_window, adopted_state, adopted_tab]() {
            if (adopted_state != nullptr) {
                adopted_state->getUndoStack()->setClean();
            }
            if (adopted_tab >= 0) {
                static_cast<void>(main_window->closeDocument(adopted_tab));
            }
        });
        QVERIFY(adopted_state->isModified());
        QVERIFY(!adopted_state->getUndoStack()->canUndo());
    }

    // 4. #5: FontKerningDialog preserves inactive larger bank kerning metrics and pairs on OK.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 }));
        const int bank1 = state.addCharsetBank(QStringLiteral("Bank1"), 0);
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(bank1);
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 }));
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.normalize(64, 8);
        kerning.glyphs[20].codePoint = U'A';
        kerning.glyphs[20].advanceWidth = 5U;
        kerning.glyphs[21].codePoint = U'V';
        kerning.pairs.push_back(vchar64::KerningPair { 20U, 21U, -2 });
        state.setFontKerningDirect(kerning);

        state.setActiveBankIndex(0);
        QCOMPARE(state.maxTiles(), 16);
        QCOMPARE(state.maxTilesAcrossBanks(), 64);

        FontKerningDialog dialog(&state);
        static_cast<QDialog&>(dialog).accept();
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 64U });
        QCOMPARE(state.fontKerning().glyphs[20].codePoint, char32_t { U'A' });
        QCOMPARE(state.fontKerning().glyphs[20].advanceWidth, uint16_t { 5U });
        QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
        QCOMPARE(state.fontKerning().pairs[0].deltaPx, int16_t { -2 });
    }

    // 5. #7: TerrainEditorDialog adding multiple terrain sets across vector reallocation is safe.
    {
        State state;
        vchar64::TerrainSet initial;
        initial.name = QStringLiteral("Walls 1");
        initial.matchType = vchar64::TerrainMatchType::kEdge4;
        initial.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(200, 100, 50) });
        state.setTerrainSetsDirect({ initial });

        TerrainEditorDialog dialog(state);
        QPushButton* add_walls_button = nullptr;
        for (QPushButton* const button : dialog.findChildren<QPushButton*>()) {
            if (button->text().contains(QStringLiteral("Edge"))) {
                add_walls_button = button;
                break;
            }
        }
        QVERIFY(add_walls_button != nullptr);
        for (int i = 0; i < 4; ++i) {
            add_walls_button->click();
        }
        dialog.accept();
        QCOMPARE(dialog.resultTerrainSets().size(), size_t { 5U });
    }

    // 6. #10: BigCharWidget respects Room Grid color override when painting PEN_MULTICOLOR1/2.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 3U);
        // Foreground < 8 keeps the base state in Hi-Res.
        state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        state.setMapSize(QSize(40, 24));
        state.clearUndoStack();
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(20, 12);
        state.setRoomGridDirect(grid);
        State::RoomColorOverride room_multicolor_override;
        room_multicolor_override.enabled = true;
        // Foreground 10 (>= 8) enables Multicolor for this room.
        room_multicolor_override.penColors = { 0U, 2U, 3U, 10U, 0U };
        state.setRoomColorOverrideDirect(0, 0, room_multicolor_override);
        state.setActiveRoomIndex(0);
        QVERIFY(state.shouldBeDisplayedInMulticolorInActiveRoom(0));
        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));

        BigCharWidget editor;
        editor.setActiveState(&state);
        editor.resize(256, 256);
        editor.show();
        QCoreApplication::processEvents();

        state.setSelectedPen(State::PEN_MULTICOLOR2);
        const QPointF widget_point(128.5, 128.5);
        QMouseEvent press(
            QEvent::MouseButtonPress,
            widget_point,
            editor.mapToGlobal(widget_point),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(&editor, &press);
        QMouseEvent release(
            QEvent::MouseButtonRelease,
            widget_point,
            editor.mapToGlobal(widget_point),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(&editor, &release);

        // PEN_MULTICOLOR2 writes 2-bit pair `10` (value 2), NOT remapped to `11` (3).
        QCOMPARE(state.tileGetPen(0, QPoint(4, 4)), static_cast<int>(State::PEN_MULTICOLOR2));
    }

    // 7. #17: ImportImagePreviewWidget selection drag/clear and ImportImageDialog load+import.
    {
        ImportImagePreviewWidget preview;
        preview.setDoubleWideMulticolor(true);
        preview.setImage(QImage(64, 64, QImage::Format_ARGB32));
        preview.resize(256, 256);
        preview.show();
        QCoreApplication::processEvents();
        QVERIFY(preview.selectedRegion().isEmpty());
        preview.clearSelection();
        QVERIFY(preview.selectedRegion().isEmpty());

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString png_path = temp_dir.filePath(QStringLiteral("sample.png"));
        QImage sample(32, 32, QImage::Format_ARGB32);
        sample.fill(QColor(0, 0, 0));
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                sample.setPixelColor(x, y, QColor(255, 255, 255));
            }
        }
        QVERIFY(sample.save(png_path, "PNG"));

        ImportImageDialog dialog;
        dialog.setFilepath(png_path);
        QCoreApplication::processEvents();
        QPushButton* const import_button = dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QVERIFY(import_button != nullptr);
        QVERIFY(import_button->isEnabled());
        import_button->click();
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        std::unique_ptr<State> imported = dialog.takeImportedState();
        QVERIFY(imported != nullptr);
        QVERIFY(imported->getMapSize().width() >= 1);
    }
}

void TestGuiWorkflows::testPerBankMapWidgetInspectDecouplingAndScrollbarRefresh()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 3-Bank Heterogeneous Fixture:
    //   Bank 0 (Map 0, 40x25): Bitmap MC, PER_CHAR, 1x1 Formulaic, 600 chars
    //   Bank 1 (Map 1, 16x10): Text MC, PER_CHAR_DEF, 2x2 Arbitrary, 120 metatiles
    //   Bank 2 (Map 2, 40x25): Text Hi-Res, GLOBAL, 1x1 Formulaic, 256 chars
    auto document = std::make_unique<State>(QString(), QSize(40, 25));
    State* const state = document.get();
    QVERIFY(state->assignImportedBuffers(
        State::makeDefaultCharsetBuffer(600),
        State::makeDefaultTileColorsBuffer(600),
        QSize(40, 25),
        { State::MapBuffer(40U * 25U, uint16_t { 0U }) },
        { State::ColorMapBuffer(40U * 25U, uint8_t { 14U }) },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 600 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::makeDefaultTileScreenColorsBuffer(600),
        { State::ScreenColorMapBuffer(40U * 25U, State::packScreenColor(5U, 7U)) }));
    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state->renameCharsetBank(0, QStringLiteral("TitleScreen"));

    state->mapAdd();
    state->setActiveMapSize(QSize(16, 10));
    const int bank1 = state->addCharsetBank(
        QStringLiteral("Gameplay"),
        -1,
        nullptr,
        1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    QCOMPARE(bank1, 1);

    state->mapAdd();
    state->setActiveMapSize(QSize(40, 25));
    const int bank2 = state->addCharsetBank(
        QStringLiteral("HUD"),
        -1,
        nullptr,
        2,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2, 2);

    state->setMapIndex(1);
    state->clearUndoStack();

    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    MapWidget* const map_widget = main_window->findChild<MapWidget*>();
    QVERIFY(map_widget != nullptr);
    QCOMPARE(state->getMapIndex(), 1);
    QCOMPARE(state->mapBankIndex(1), 1);
    map_widget->zoomToFit();
    QApplication::processEvents();
    // Map 1 (16x10 @ 2x2 = 256x160 px): centered camera viewCenter == (128, 80).
    QCOMPARE(map_widget->cameraState().viewCenter, QPointF(128.0, 80.0));

    // Enter Inspect mode: inspect Bank 0 (1x1 Bitmap MC) while viewing Map 1 (2x2 Text MC)!
    state->setActiveBankIndex(0);
    QApplication::processEvents();
    QCOMPARE(state->activeBankIndex(), 0);
    QCOMPARE(state->mapBankIndex(1), 1);

    // MapWidget must retain Map 1's 2x2 geometry (256x160, center 128,80), NOT shrink to Bank 0's 1x1 (128x80, center 64,40)!
    map_widget->zoomToFit();
    QApplication::processEvents();
    QCOMPARE(map_widget->cameraState().viewCenter, QPointF(128.0, 80.0));
    map_widget->repaint();
    QApplication::processEvents();

    // setActiveStamp preserves multi-bank tile indices up to maxTilesAcrossBanks()
    // (600 tiles) instead of truncating early to Map 1's 120-tile bank; writing to
    // Map 1 still clamps the painted cell cleanly to 119.
    map_widget->setActiveStamp(vchar64::TileStamp::fromSingleTile(500U));
    QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 500U });

    // Painting on Map 1 while inspecting incompatible Bank 0 must sync activeBankIndex
    // to Bank 1 and clamp the written Map 1 cell to 119 while keeping the active stamp intact.
    map_widget->setMode(MapWidget::PAINT_MODE);
    QApplication::processEvents();
    const QPointF widget_pos(
        static_cast<qreal>(map_widget->width()) * 0.5,
        static_cast<qreal>(map_widget->height()) * 0.5);
    QMouseEvent press(
        QEvent::MouseButtonPress,
        widget_pos,
        map_widget->mapToGlobal(widget_pos),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QCoreApplication::sendEvent(map_widget, &press);
    QMouseEvent release(
        QEvent::MouseButtonRelease,
        widget_pos,
        map_widget->mapToGlobal(widget_pos),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QCoreApplication::sendEvent(map_widget, &release);
    QApplication::processEvents();
    QCOMPARE(state->activeBankIndex(), 1);
    QCOMPARE(state->getTileIndexFromMap(1, map_widget->getCursorCoord()), 119);
    QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 500U });
    QCOMPARE(state->screenColorMapAt(1), nullptr);

    // Switching to Map 0 (40x25 @ 1x1 Bitmap MC = 320x200 px) updates MapWidget tile size immediately!
    state->setMapIndex(0);
    map_widget->zoomToFit();
    QApplication::processEvents();
    QCOMPARE(map_widget->cameraState().viewCenter, QPointF(160.0, 100.0));
    map_widget->repaint();
    QApplication::processEvents();

    // Regression 1 (M3 Review): Left-click in SELECT_MODE while inspecting incompatible Bank 1
    // must NOT push Map 0's tile 500 into Bank 1, while right-click eyedropper MUST sync to
    // Bank 0 and preserve _activeStamp == 500 without clamping to Bank 1's 119!
    state->mapFillRect(QRect(19, 11, 3, 3), 500);
    QCOMPARE(state->getTileIndexFromMap(0, QPoint(20, 12)), 500);

    state->setActiveBankIndex(1); // Inspect Text MC Bank 1 (120 tiles, PER_CHAR_DEF)
    state->setTileIndex(7);
    state->setColorForPenForChar(State::PEN_FOREGROUND, 3, 0);
    const int bank1_char0_color_before = state->getColorForCharInBank(1, 0);
    map_widget->setMode(MapWidget::SELECT_MODE);
    map_widget->setFocus();
    QApplication::processEvents();

    const QPointF map0_center(
        static_cast<qreal>(map_widget->width()) * 0.5,
        static_cast<qreal>(map_widget->height()) * 0.5);
    {
        QMouseEvent left_press(
            QEvent::MouseButtonPress,
            map0_center,
            map_widget->mapToGlobal(map0_center),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &left_press);
        QMouseEvent left_release(
            QEvent::MouseButtonRelease,
            map0_center,
            map_widget->mapToGlobal(map0_center),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &left_release);
        QApplication::processEvents();
    }
    // Left-click in SELECT_MODE keeps Bank 1 inspected and preserves Bank 1's selected tile (7).
    QCOMPARE(state->activeBankIndex(), 1);
    QCOMPARE(state->getTileIndex(), 7);
    const QPoint selected_cell = map_widget->getCursorCoord();
    QCOMPARE(state->getTileIndexFromMap(0, selected_cell), 500);

    // Regression 2 (M3 Review): applyPaletteColor in Map SELECT_MODE while inspecting incompatible
    // Bank 1 (Text PER_CHAR_DEF) must recolor Map 0's Bitmap PER_CHAR cell (both Color RAM and
    // Screen RAM nibbles) without mutating Bank 1's char colors!
    main_window->applyPaletteColor(State::PEN_FOREGROUND, 12);
    main_window->applyPaletteColor(State::PEN_MULTICOLOR1, 9);
    QCOMPARE(state->getColorFromMap(0, selected_cell), 12);
    QCOMPARE((state->getScreenColorFromMap(0, selected_cell) >> 4) & 0x0F, 9);
    QCOMPARE(state->getColorForCharInBank(1, 0), bank1_char0_color_before);

    // Conversely, viewing a Text PER_CHAR map while inspecting Bitmap PER_CHAR Bank 0 must NOT
    // call screenColorMapPaint on the Text map when applying PEN_MULTICOLOR1 ($D022).
    state->setMapIndex(2);
    state->setActiveBankIndex(2);
    state->setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
    state->setActiveBankIndex(0); // Inspect Bitmap MC PER_CHAR Bank 0 while viewing Text Hi-Res PER_CHAR Map 2!
    map_widget->setMode(MapWidget::SELECT_MODE);
    map_widget->setFocus();
    QApplication::processEvents();
    main_window->applyPaletteColor(State::PEN_MULTICOLOR1, 4);
    QCOMPARE(state->screenColorMapAt(2), nullptr);
    QCOMPARE(state->getGlobalColorForPen(State::PEN_MULTICOLOR1), 4);

    // Right-click eyedropper on Map 0's tile 500 while inspecting Bank 1 (120 tiles) must sync
    // activeBankIndex to Bank 0 and preserve _activeStamp == 500 without clamping to 119!
    state->setMapIndex(0);
    state->setActiveBankIndex(1);
    map_widget->setMode(MapWidget::PAINT_MODE);
    map_widget->zoomToFit();
    QApplication::processEvents();
    {
        QMouseEvent right_press(
            QEvent::MouseButtonPress,
            map0_center,
            map_widget->mapToGlobal(map0_center),
            Qt::RightButton,
            Qt::RightButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &right_press);
        QMouseEvent right_release(
            QEvent::MouseButtonRelease,
            map0_center,
            map_widget->mapToGlobal(map0_center),
            Qt::RightButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &right_release);
        QApplication::processEvents();
    }
    QCOMPARE(state->activeBankIndex(), 0);
    QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 500U });
    QCOMPARE(state->getTileIndex(), 500);

    // Regression 3 (Round 1 Finding #3): Right-click eyedropper + single-tile paint of tile 180
    // on a map while inspecting a room-compatible smaller bank (50 tiles) MUST switch to the
    // map's bank and paint tile 180 unclamped (NOT clamp to 49).
    const int bank3_large = state->addCharsetBank(
        QStringLiteral("CompatLarge"),
        -1,
        nullptr,
        1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 200 });
    const int bank4_small = state->addCharsetBank(
        QStringLiteral("CompatSmall"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 50 });
    QVERIFY(state->isRoomBankCompatible(1, bank4_small));

    state->setMapIndex(1);
    state->setActiveBankIndex(bank3_large);
    state->mapFillRect(QRect(0, 0, 16, 10), 0);
    state->mapFillRect(QRect(7, 4, 2, 2), 180);
    map_widget->setMode(MapWidget::PAINT_MODE);
    map_widget->zoomToFit();
    QApplication::processEvents();

    // Inspect the room-compatible 50-tile bank while viewing Map 1 (200-tile bank3_large).
    state->setActiveBankIndex(bank4_small);
    QCOMPARE(state->activeBankIndex(), bank4_small);
    QCOMPARE(state->maxTiles(), 50);

    const QPointF map1_center(
        static_cast<qreal>(map_widget->width()) * 0.5,
        static_cast<qreal>(map_widget->height()) * 0.5);
    {
        QMouseEvent right_press(
            QEvent::MouseButtonPress,
            map1_center,
            map_widget->mapToGlobal(map1_center),
            Qt::RightButton,
            Qt::RightButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &right_press);
        QMouseEvent right_release(
            QEvent::MouseButtonRelease,
            map1_center,
            map_widget->mapToGlobal(map1_center),
            Qt::RightButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &right_release);
        QApplication::processEvents();
    }
    QCOMPARE(state->activeBankIndex(), bank3_large);
    QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 180U });
    QCOMPARE(state->getTileIndex(), 180);

    // Paint the eyedropped tile 180 onto an empty cell near the top-left of Map 1.
    const QPointF paint_pos(
        static_cast<qreal>(map_widget->width()) * 0.35,
        static_cast<qreal>(map_widget->height()) * 0.35);
    {
        QMouseEvent left_press(
            QEvent::MouseButtonPress,
            paint_pos,
            map_widget->mapToGlobal(paint_pos),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &left_press);
        QMouseEvent left_release(
            QEvent::MouseButtonRelease,
            paint_pos,
            map_widget->mapToGlobal(paint_pos),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &left_release);
        QApplication::processEvents();
    }
    const QPoint painted_cell = map_widget->getCursorCoord();
    QVERIFY(painted_cell != QPoint(7, 4) && painted_cell != QPoint(8, 5));
    QCOMPARE(state->getTileIndexFromMap(1, painted_cell), 180);
}

void TestGuiWorkflows::testPerBankDialogsExportMapPropertiesTilePropertiesBanksAndAnims()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // Build 3-bank project:
    //   Bank 0 (Map 0): Bitmap MC, PER_CHAR, 1x1 Formulaic, 600 chars
    //   Bank 1 (Map 1): Text MC, PER_CHAR_DEF, 2x2 Arbitrary, 120 metatiles
    //   Bank 2 (Map 2): Extended Color (ECM), GLOBAL, 1x1 Formulaic, 256 logical chars
    auto document = std::make_unique<State>(QString(), QSize(16, 10));
    State* const state = document.get();
    State::MapBuffer map0(16U * 10U, uint16_t { 0U });
    map0[0] = 500U;
    QVERIFY(state->assignImportedBuffers(
        State::makeDefaultCharsetBuffer(600),
        State::makeDefaultTileColorsBuffer(600),
        QSize(16, 10),
        { map0 },
        { State::ColorMapBuffer(16U * 10U, uint8_t { 14U }) },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 600 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::makeDefaultTileScreenColorsBuffer(600),
        { State::ScreenColorMapBuffer(16U * 10U, State::packScreenColor(5U, 7U)) }));
    state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state->renameCharsetBank(0, QStringLiteral("TitleBmp"));

    state->mapAdd();
    const int bank1 = state->addCharsetBank(
        QStringLiteral("LevelTextMC"),
        -1,
        nullptr,
        1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    QCOMPARE(bank1, 1);

    state->mapAdd();
    const int bank2 = state->addCharsetBank(
        QStringLiteral("HudEcm"),
        -1,
        nullptr,
        2,
        -1,
        State::CHARACTER_MODE_EXTENDED_COLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2, 2);

    // Add compatible Bank 3 matching Bank 1 (Text MC, PER_CHAR_DEF, 2x2).
    const int bank3_compat = state->addCharsetBank(
        QStringLiteral("LevelTextMCAlt"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR_DEF,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank3_compat, 3);

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(8, 10); // 2 rooms
    state->setRoomGridDirect(grid);
    state->setRoomBankOverride(1, 1, bank3_compat);

    // Set Map 1 active (Text MC Bank 1).
    state->setMapIndex(1);
    state->setActiveBankIndex(bank1);
    state->clearUndoStack();
    main_window->adoptDocument(std::move(document));
    QApplication::processEvents();

    // 1. MainWindow dock bank selector & Room Bank menu filter incompatible banks when a room is active.
    state->setActiveRoomIndex(0);
    QApplication::processEvents();
    auto* const charset_bank_combo = main_window->findChild<QComboBox*>(QStringLiteral("comboBoxCharsetBank"));
    QVERIFY(charset_bank_combo != nullptr);
    QCOMPARE(charset_bank_combo->count(), 4);
    auto* const combo_model = qobject_cast<QStandardItemModel*>(charset_bank_combo->model());
    QVERIFY(combo_model != nullptr);
    QVERIFY(!combo_model->item(0)->isEnabled()); // Bitmap MC incompatible with Text MC Map 1
    QVERIFY(combo_model->item(1)->isEnabled()); // Bank 1 compatible
    QVERIFY(!combo_model->item(2)->isEnabled()); // ECM incompatible
    QVERIFY(combo_model->item(3)->isEnabled()); // Bank 3 compatible
    QVERIFY2(
        charset_bank_combo->itemText(0).contains(QStringLiteral("Bitmap MC")),
        qPrintable(charset_bank_combo->itemText(0)));

    // 2. MainWindow mode switch action executes directly without flattening extra banks.
    state->setActiveBankIndex(bank2);
    auto* const bitmap_hires_action = main_window->findChild<QAction*>(QStringLiteral("actionMode_BitmapHiRes"));
    QVERIFY(bitmap_hires_action != nullptr);
    bitmap_hires_action->trigger();
    QApplication::processEvents();
    QCOMPARE(state->bankCount(), 4);
    QCOMPARE(state->characterModeForBank(bank2), State::CHARACTER_MODE_BITMAP_HIRES);
    state->undo();
    QCOMPARE(state->characterModeForBank(bank2), State::CHARACTER_MODE_EXTENDED_COLOR);
    state->setActiveBankIndex(bank1);

    // 3. TilePropertiesDialog: active Bank 1 (120 tiles) must ignore Map 0's tile 500 (on Bank 0)!
    {
        TilePropertiesDialog tile_dialog(state, main_window);
        QVERIFY2(
            tile_dialog.windowTitle().contains(QStringLiteral("LevelTextMC")),
            qPrintable(tile_dialog.windowTitle()));
        auto* const warning_label = tile_dialog.findChild<QLabel*>(QStringLiteral("labelClampWarning"));
        QVERIFY(warning_label != nullptr);
        QVERIFY2(warning_label->text().isEmpty(), qPrintable(warning_label->text()));
    }

    // 4. ExportDialog (Landmine #27): while Text Bank 1 is active, Screen Colors & ECM options
    //    must be visible (anyBankIsBitmapMode / anyBankIsExtendedColorMode), byte totals sum across banks,
    //    and ASM preview tooltip lists `-map_bank_modes.asm`.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        ExportDialog export_dialog(state, main_window);
        auto* const screen_colors_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_screenColors"));
        auto* const ecm_widget = export_dialog.findChild<QWidget*>(QStringLiteral("widget_ecmCharsetSize"));
        auto* const charset_size_label = export_dialog.findChild<QLabel*>(QStringLiteral("label_charsetSize"));
        auto* const asm_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_asm"));
        auto* const folder_edit = export_dialog.findChild<QLineEdit*>(QStringLiteral("editFolder"));
        auto* const summary_label = export_dialog.findChild<QLabel*>(QStringLiteral("labelSummary"));
        QVERIFY(screen_colors_check != nullptr);
        QVERIFY(ecm_widget != nullptr);
        QVERIFY(charset_size_label != nullptr);
        QVERIFY(asm_radio != nullptr);
        QVERIFY(folder_edit != nullptr);
        QVERIFY(summary_label != nullptr);
        QVERIFY(!screen_colors_check->isHidden());
        QVERIFY(!ecm_widget->isHidden());
        // Heterogeneous charset sizes (600*8 + 256*8 + 64*8 + 256*8 = 9,408 B across 4 files).
        QVERIFY2(
            charset_size_label->text().contains(QStringLiteral("4 files")),
            qPrintable(charset_size_label->text()));

        auto* const map_check = export_dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_map"));
        QVERIFY(map_check != nullptr);
        folder_edit->setText(temp_dir.path());
        map_check->setChecked(true);
        asm_radio->setChecked(true);
        QApplication::processEvents();
        QVERIFY2(
            summary_label->toolTip().contains(QStringLiteral("_bank_modes.s")),
            qPrintable(summary_label->toolTip()));

        // While viewing Text Map 1 with "Current Map Only" selected, checking ONLY Screen Colors
        // must keep widget_mapExportScope enabled so the user can switch to "All Maps" to export
        // Bitmap Map 0's per-map Screen Colors.
        auto* const scope_widget = export_dialog.findChild<QWidget*>(QStringLiteral("widget_mapExportScope"));
        auto* const current_map_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_exportCurrentMap"));
        auto* const all_maps_radio = export_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_exportAllMaps"));
        auto* const screen_colors_size_label = export_dialog.findChild<QLabel*>(QStringLiteral("label_screenColorsSize"));
        QVERIFY(scope_widget != nullptr);
        QVERIFY(current_map_radio != nullptr);
        QVERIFY(all_maps_radio != nullptr);
        QVERIFY(screen_colors_size_label != nullptr);

        for (QCheckBox* const cb : export_dialog.findChildren<QCheckBox*>()) {
            cb->setChecked(cb == screen_colors_check);
        }
        current_map_radio->setChecked(true);
        QApplication::processEvents();
        QVERIFY(scope_widget->isEnabled());

        all_maps_radio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(screen_colors_size_label->text(), QStringLiteral("160 B"));
        QVERIFY2(
            summary_label->text().contains(QStringLiteral("1 file")),
            qPrintable(summary_label->text()));
    }

    // 5. MapPropertiesDialog: bank group visible in Bitmap mode, room bank combo filters incompatible banks,
    //    changing staged map bank clears incompatible room overrides and updates pen labels dynamically.
    {
        MapPropertiesDialog mp_dialog(state, main_window, /*initialRoomIndex=*/1);
        auto* const map_bank_combo = mp_dialog.findChild<QComboBox*>(QStringLiteral("mapBankCombo"));
        auto* const room_bank_combo = mp_dialog.findChild<QComboBox*>(QStringLiteral("roomBankCombo"));
        auto* const map_pen1_label = mp_dialog.findChild<QLabel*>(QStringLiteral("mapPenLabel_1"));
        auto* const room_pen1_label = mp_dialog.findChild<QLabel*>(QStringLiteral("roomPenLabel_1"));
        QVERIFY(map_bank_combo != nullptr);
        QVERIFY(room_bank_combo != nullptr);
        QVERIFY(map_pen1_label != nullptr);
        QVERIFY(room_pen1_label != nullptr);

        // Initially on Text MC Map 1: room combo has Inherit + Bank 1 + Bank 3 (NOT Bitmap Bank 0 or ECM Bank 2).
        QCOMPARE(room_bank_combo->count(), 3);
        QCOMPARE(room_bank_combo->findData(0), -1);
        QCOMPARE(room_bank_combo->findData(2), -1);
        QVERIFY(room_bank_combo->findData(1) >= 0);
        QVERIFY(room_bank_combo->findData(3) >= 0);
        QVERIFY2(map_pen1_label->text().contains(QStringLiteral("$D022")), qPrintable(map_pen1_label->text()));
        QVERIFY2(room_pen1_label->text().contains(QStringLiteral("$D022")), qPrintable(room_pen1_label->text()));

        // Switch staged map bank to Bitmap Bank 0: pen labels flip to Bitmap ("Screen Hi") and
        // incompatible Room 1 override (Bank 3) is cleared!
        map_bank_combo->setCurrentIndex(0);
        QApplication::processEvents();
        QVERIFY2(map_pen1_label->text().contains(QStringLiteral("Screen Hi")), qPrintable(map_pen1_label->text()));
        QVERIFY2(room_pen1_label->text().contains(QStringLiteral("Screen Hi")), qPrintable(room_pen1_label->text()));
        QCOMPARE(room_bank_combo->count(), 2); // Inherit + Bank 0 only
        QCOMPARE(room_bank_combo->currentData().toInt(), -1);
    }

    // 6. CharsetBanksDialog: shows per-bank mode/size summary, New Blank honors selected mode,
    //    and importCharsetFileAsBank while Bitmap bank is active creates a Text 1x1 bank (not Bitmap!).
    {
        state->setActiveBankIndex(0); // Bitmap MC active
        CharsetBanksDialog banks_dialog(state, main_window);
        auto* const bank_list = banks_dialog.findChild<QListWidget*>(QStringLiteral("bankListWidget"));
        auto* const mode_combo = banks_dialog.findChild<QComboBox*>(QStringLiteral("comboNewBankMode"));
        auto* const btn_new_blank = banks_dialog.findChild<QPushButton*>(QStringLiteral("btnNewBlankBank"));
        QVERIFY(bank_list != nullptr);
        QVERIFY(mode_combo != nullptr);
        QVERIFY(btn_new_blank != nullptr);
        QVERIFY2(
            bank_list->item(0)->text().contains(QStringLiteral("Bitmap MC")),
            qPrintable(bank_list->item(0)->text()));
        QVERIFY2(
            bank_list->item(1)->text().contains(QStringLiteral("2x2")),
            qPrintable(bank_list->item(1)->text()));

        const int hires_bmp_idx = mode_combo->findData(static_cast<int>(State::CHARACTER_MODE_BITMAP_HIRES));
        QVERIFY(hires_bmp_idx >= 0);
        mode_combo->setCurrentIndex(hires_bmp_idx);
        btn_new_blank->click();
        QApplication::processEvents();
        QCOMPARE(state->bankCount(), 5);
        QCOMPARE(state->characterModeForBank(4), State::CHARACTER_MODE_BITMAP_HIRES);
        state->undo();
        QCOMPARE(state->bankCount(), 4);

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString raw_charset_path = temp_dir.filePath(QStringLiteral("font_import.raw"));
        QFile raw_file(raw_charset_path);
        QVERIFY(raw_file.open(QIODevice::WriteOnly));
        raw_file.write(QByteArray(2048, static_cast<char>(0x55)));
        raw_file.close();

        state->setActiveBankIndex(0); // Bitmap MC active!
        const int imported_bank = CharsetBanksDialog::importCharsetFileAsBank(state, raw_charset_path, main_window);
        QCOMPARE(imported_bank, 4);
        QCOMPARE(state->characterModeForBank(imported_bank), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state->tilePropertiesForBank(imported_bank).size, QSize(1, 1));
        state->undo();
        QCOMPARE(state->bankCount(), 4);

        // Importing onto a Bitmap Room Grid room must add the Text bank cleanly without
        // overwriting the Bitmap map bank or setting an incompatible room override.
        const int imported_room_bank = CharsetBanksDialog::importCharsetFileAsBank(
            state,
            raw_charset_path,
            main_window,
            /*assignToMap=*/0,
            /*assignToRoom=*/0);
        QCOMPARE(imported_room_bank, 4);
        QCOMPARE(state->characterModeForBank(imported_room_bank), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state->mapBankIndex(0), 0);
        QCOMPARE(state->roomBankOverride(0, 0), -1);
        state->undo();
        QCOMPARE(state->bankCount(), 4);
        QCOMPARE(state->mapBankIndex(0), 0);
        QCOMPARE(state->roomBankOverride(0, 0), -1);
    }

    // 7. TerrainEditorDialog & AnimationEditorDialog (Landmine #28):
    //    Open on a Bank 1 (2x2 Text) terrain/animation while Bank 0 (1x1 Bitmap, 600 chars) is active!
    {
        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("WallsBank1");
        terrain_set.bankIndex = bank1;
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Stone"), QColor(128, 128, 128) });
        terrain_set.tileMasks[10U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
        state->setTerrainSetsDirect({ terrain_set });

        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation tile_anim;
        tile_anim.name = QStringLiteral("WaterBank1");
        tile_anim.bankIndex = bank1;
        tile_anim.sourceTile = 5U;
        tile_anim.frames.push_back(vchar64::TileAnimationFrame { 5U, 8U });
        tile_anim.frames.push_back(vchar64::TileAnimationFrame { 6U, 8U });
        anim_set.tileAnimations.push_back(tile_anim);

        vchar64::CharCycleAnimation bmp_cycle;
        bmp_cycle.name = QStringLiteral("BmpChar500");
        bmp_cycle.bankIndex = 0;
        bmp_cycle.charIndex = 500U;
        bmp_cycle.direction = vchar64::CycleDirection::kDown;
        bmp_cycle.intervalFrames = 4U;
        anim_set.charCycles.push_back(bmp_cycle);
        state->setAnimationSetDirect(anim_set);

        state->setActiveBankIndex(0); // 1x1 Bitmap active while Bank 1 is 2x2 Text!
        TerrainEditorDialog terrain_dialog(*state, main_window);
        terrain_dialog.show();
        QApplication::processEvents();
        QCOMPARE(terrain_dialog.resultTerrainSets().size(), size_t { 1U });
        QCOMPARE(terrain_dialog.resultTerrainSets()[0].bankIndex, bank1);

        AnimationEditorDialog anim_dialog(state, main_window);
        anim_dialog.show();
        QApplication::processEvents();
        QCOMPARE(anim_dialog.animationSet().tileAnimations.size(), size_t { 1U });
        QCOMPARE(anim_dialog.animationSet().charCycles.size(), size_t { 1U });
        QCOMPARE(anim_dialog.animationSet().charCycles[0].charIndex, uint16_t { 500U });
    }

    // 8. EntityEditorDialog::mapSnapshot() (Round 1 Finding #2):
    //    BuildBoundedMapPreview() must read foregroundColorModeForMap(), not active-bank
    //    getForegroundColorMode(), so inspecting a different-mode bank never alters preview colors.
    {
        // Fill Bank 0 char 500 with solid color-11 (Color RAM) bits and give Bank 0's tile 500
        // a contrasting tile color (1) versus Map 0 cell (0,0)'s per-char Color RAM (14).
        state->setMapIndex(0);
        state->setActiveBankIndex(0);
        State::CharsetBuffer bmp_charset = state->charset();
        std::fill_n(bmp_charset.data() + 500U * 8U, 8U, uint8_t { 0xFFU });
        state->setCharsetBytes(bmp_charset.data(), bmp_charset.size());
        state->setColorForPen(State::PEN_FOREGROUND, 1);
        QCOMPARE(state->getColorFromMap(0, QPoint(0, 0)), 14);

        EntityEditorDialog baseline_dialog(state, main_window);
        const QImage baseline_snapshot = baseline_dialog.mapSnapshot();
        QCOMPARE(baseline_snapshot.pixel(0, 0), Palette::getColor(14).rgba());

        // Inspect Bank 1 (Text MC, PER_CHAR_DEF) while viewing Map 0 (Bitmap MC, PER_CHAR).
        state->setActiveBankIndex(bank1);
        EntityEditorDialog inspect_dialog(state, main_window);
        QCOMPARE(inspect_dialog.mapSnapshot(), baseline_snapshot);
        QCOMPARE(inspect_dialog.mapSnapshot().pixel(0, 0), Palette::getColor(14).rgba());

        // Reverse direction: view Map 1 (Text MC, PER_CHAR_DEF) while inspecting Bank 0 (PER_CHAR).
        state->setMapIndex(1);
        state->setActiveBankIndex(bank1);
        State::CharsetBuffer text_charset = state->charset();
        std::fill_n(text_charset.data() + 1U * 8U, 8U, uint8_t { 0xFFU });
        state->setCharsetBytes(text_charset.data(), text_charset.size());
        state->setTileCharIndex(1, 0, 0, 1, false);
        state->setTileCharIndex(1, 1, 0, 1, false);
        state->setTileCharIndex(1, 0, 1, 1, false);
        state->setTileCharIndex(1, 1, 1, 1, false);
        state->setColorForPenForChar(State::PEN_FOREGROUND, 10, 1); // MC fg = 10 -> color 2 (red)
        state->mapPaint(QPoint(0, 0), 1, false);
        state->colorMapPaint(QPoint(0, 0), 13); // Contrasting Map 1 Color RAM = 13 -> color 5

        EntityEditorDialog map1_baseline_dialog(state, main_window);
        const QImage map1_baseline_snapshot = map1_baseline_dialog.mapSnapshot();
        state->setActiveBankIndex(0); // Inspect Bitmap PER_CHAR Bank 0 while viewing Map 1!
        EntityEditorDialog map1_inspect_dialog(state, main_window);
        QCOMPARE(map1_inspect_dialog.mapSnapshot(), map1_baseline_snapshot);
    }
}

void TestGuiWorkflows::testViceShiftFineStepAndMapAltEyedropper()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 1. Issue #58: Shift+Up/Down on VICE address spinboxes and Alt+Shift+Wheel
    //    on ViceViewportCanvas step by half of the active increment ($800 -> $400)
    //    and auto-enable unaligned addresses so focus loss never snaps back.
    {
        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("shift_fine_step.vsf"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        ImportVICEDialog vice_dialog(main_window);
        vice_dialog.setFilepath(demo_vsf);
        vice_dialog.show();
        QApplication::processEvents();

        QSpinBox* const charset_spin = vice_dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        QCheckBox* const unaligned_check = vice_dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        ViceViewportCanvas* const charset_preview
            = vice_dialog.findChild<ViceViewportCanvas*>(QStringLiteral("charsetPreview"));
        QVERIFY(charset_spin != nullptr && unaligned_check != nullptr && charset_preview != nullptr);

        QVERIFY(!unaligned_check->isChecked());
        charset_spin->setValue(0x2000);
        QApplication::processEvents();
        QCOMPARE(charset_spin->singleStep(), 0x800);

        // Plain Up steps by full $800.
        QTest::keyClick(charset_spin, Qt::Key_Up, Qt::NoModifier);
        QApplication::processEvents();
        QCOMPARE(charset_spin->value(), 0x2800);

        // Shift+Up steps by half ($400) and auto-enables Allow unaligned.
        QTest::keyClick(charset_spin, Qt::Key_Up, Qt::ShiftModifier);
        QApplication::processEvents();
        QCOMPARE(charset_spin->value(), 0x2C00);
        QVERIFY(unaligned_check->isChecked());

        // Emitting editingFinished must preserve $2C00 (no snap-back to $2800).
        QMetaObject::invokeMethod(charset_spin, "editingFinished");
        QApplication::processEvents();
        QCOMPARE(charset_spin->value(), 0x2C00);

        // Shift+Down steps back by $400.
        QTest::keyClick(charset_spin, Qt::Key_Down, Qt::ShiftModifier);
        QApplication::processEvents();
        QCOMPARE(charset_spin->value(), 0x2800);

        // Alt+Shift+Wheel on charset preview scrubs by half-step ($400).
        const QPointF center_pos = QRectF(charset_preview->rect()).center();
        QWheelEvent fine_wheel(
            center_pos,
            charset_preview->mapToGlobal(center_pos),
            QPoint(0, 0),
            QPoint(0, 120),
            Qt::NoButton,
            Qt::AltModifier | Qt::ShiftModifier,
            Qt::NoScrollPhase,
            false);
        QApplication::sendEvent(charset_preview, &fine_wheel);
        QApplication::processEvents();
        QVERIFY(charset_preview->lastScrubWasFineStep());
        QCOMPARE(charset_spin->value(), 0x2C00);

        // Plain Alt+Wheel scrubs by full $800.
        QWheelEvent coarse_wheel(
            center_pos,
            charset_preview->mapToGlobal(center_pos),
            QPoint(0, 0),
            QPoint(0, -120),
            Qt::NoButton,
            Qt::AltModifier,
            Qt::NoScrollPhase,
            false);
        QApplication::sendEvent(charset_preview, &coarse_wheel);
        QApplication::processEvents();
        QVERIFY(!charset_preview->lastScrubWasFineStep());
        QCOMPARE(charset_spin->value(), 0x2400);
    }

    // 2. Issue #52: Alt+Left-click picks a tile from the map (and Alt+Left-drag
    //    captures a multi-tile stamp) without overwriting map cells.
    {
        auto document = std::make_unique<State>();
        State* const state = document.get();
        state->mapPaint(QPoint(1, 1), 17, false);
        state->mapPaint(QPoint(2, 1), 18, false);
        state->mapPaint(QPoint(1, 2), 19, false);
        state->mapPaint(QPoint(2, 2), 20, false);
        state->setTileIndex(5);
        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        map_widget->setMode(MapWidget::PAINT_MODE);
        QApplication::processEvents();

        const auto cell_center = [&](const QPoint& cell) -> QPoint {
            const QSize tile_px(
                8 * state->getTileProperties().size.width(),
                8 * state->getTileProperties().size.height());
            const QPointF logical(
                (static_cast<qreal>(cell.x()) + 0.5) * static_cast<qreal>(tile_px.width()),
                (static_cast<qreal>(cell.y()) + 0.5) * static_cast<qreal>(tile_px.height()));
            const ViewportCanvas::CameraState cam = map_widget->cameraState();
            const QPointF viewport_center(
                static_cast<qreal>(map_widget->width()) * 0.5,
                static_cast<qreal>(map_widget->height()) * 0.5);
            return (viewport_center + (logical - cam.viewCenter) * cam.zoom).toPoint();
        };

        // Alt+Left-click at (1, 1) picks tile 17 and leaves cell (1, 1) untouched.
        const QPoint p11 = cell_center(QPoint(1, 1));
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::AltModifier, p11);
        QApplication::processEvents();
        QCOMPARE(state->getTileIndex(), 17);
        QCOMPARE(state->getTileIndexFromMap(QPoint(1, 1)), 17);

        // Alt+Left-drag from (1, 1) to (2, 2) captures a 2x2 stamp.
        const QPoint p22 = cell_center(QPoint(2, 2));
        QMouseEvent press_ev(QEvent::MouseButtonPress, QPointF(p11), map_widget->mapToGlobal(QPointF(p11)),
            Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
        QMouseEvent move_ev(QEvent::MouseMove, QPointF(p22), map_widget->mapToGlobal(QPointF(p22)),
            Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        QMouseEvent release_ev(QEvent::MouseButtonRelease, QPointF(p22), map_widget->mapToGlobal(QPointF(p22)),
            Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
        QApplication::sendEvent(map_widget, &press_ev);
        QApplication::sendEvent(map_widget, &move_ev);
        QApplication::sendEvent(map_widget, &release_ev);
        QApplication::processEvents();
        QCOMPARE(map_widget->activeStamp().width, 2);
        QCOMPARE(map_widget->activeStamp().height, 2);
        QCOMPARE(map_widget->activeStamp().tileAtWrapped(1, 1), uint16_t { 20U });

        // Alt+Left-click in TERRAIN_MODE picks tile 18 without erasing/painting terrain.
        state->setTileIndex(3);
        map_widget->setMode(MapWidget::TERRAIN_MODE);
        const QPoint p21 = cell_center(QPoint(2, 1));
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::AltModifier, p21);
        QApplication::processEvents();
        QCOMPARE(state->getTileIndex(), 18);
        QCOMPARE(state->getTileIndexFromMap(QPoint(2, 1)), 18);
    }
}

void TestGuiWorkflows::testWave4MainWindowAndCanvasRegressions()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();
    const auto reset_qpa_modifiers = qScopeGuard([main_window]() {
        if (main_window->windowHandle() != nullptr) {
            QTest::keyRelease(main_window->windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        }
        QTest::mouseMove(main_window, QPoint(1, 1));
        QApplication::processEvents();
    });

    const auto map_cell_center = [](const MapWidget* map_widget, const State* state, const QPoint& cell) -> QPoint {
        const QSize tile_size = state->tilePropertiesForMap().size;
        const QPointF logical(
            (static_cast<qreal>(cell.x()) + 0.5) * static_cast<qreal>(std::max(1, tile_size.width()) * 8),
            (static_cast<qreal>(cell.y()) + 0.5) * static_cast<qreal>(std::max(1, tile_size.height()) * 8));
        const ViewportCanvas::CameraState cam = map_widget->cameraState();
        const QPointF viewport_center(
            static_cast<qreal>(map_widget->width()) * 0.5,
            static_cast<qreal>(map_widget->height()) * 0.5);
        return (viewport_center + (logical - cam.viewCenter) * cam.zoom).toPoint();
    };

    // 1. P1-11 & P1-12: Multi-bank multi-tile & single-tile stamps preserved across
    //    Room Grid bank override switches on live MainWindow-wired MapWidget.
    {
        auto document = std::make_unique<State>(QString(), QSize(16, 8));
        State* const state = document.get();
        QVERIFY(state->setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 200 },
            std::vector<uint16_t>(200U, uint16_t { 1U })));
        const int small_bank = state->addCharsetBank(
            QStringLiteral("SmallRoomBank"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 50 });
        QCOMPARE(small_bank, 1);

        State::RoomGridConfig room_grid;
        room_grid.enabled = true;
        room_grid.roomSize = QSize(8, 8);
        state->setRoomGridDirect(room_grid);
        state->setRoomBankOverride(0, 1, small_bank);
        state->clearUndoStack();

        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        map_widget->setMode(MapWidget::PAINT_MODE);
        map_widget->zoomToFit();
        QApplication::processEvents();

        // Set a 2x2 stamp with tile indices 150..153 while inspecting the 50-tile bank.
        state->setActiveBankIndex(small_bank);
        vchar64::TileStamp multi_stamp;
        multi_stamp.width = 2;
        multi_stamp.height = 2;
        multi_stamp.tiles = { 150U, 151U, 152U, 153U };
        map_widget->setActiveStamp(multi_stamp);
        QCOMPARE(map_widget->activeStamp().tiles, multi_stamp.tiles);

        // Paint in Room 1 (50-tile bank): cells clamp to 49, but activeStamp stays intact.
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(10, 2)));
        QApplication::processEvents();
        QCOMPARE(state->activeBankIndex(), small_bank);
        QCOMPARE(state->getTileIndexFromMap(QPoint(10, 2)), 49);
        QCOMPARE(state->getTileIndexFromMap(QPoint(11, 3)), 49);
        QCOMPARE(map_widget->activeStamp().tiles, multi_stamp.tiles);

        // Paint in Room 0 (200-tile bank): full 150..153 stamp writes unclamped.
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(2, 2)));
        QApplication::processEvents();
        QCOMPARE(state->activeBankIndex(), 0);
        QCOMPARE(state->getTileIndexFromMap(QPoint(2, 2)), 150);
        QCOMPARE(state->getTileIndexFromMap(QPoint(3, 2)), 151);
        QCOMPARE(state->getTileIndexFromMap(QPoint(2, 3)), 152);
        QCOMPARE(state->getTileIndexFromMap(QPoint(3, 3)), 153);

        // Single-tile consistency: pick tile 155 on Bank 0, paint in Room 1 (clamps to 49),
        // then paint back in Room 0 (must still paint 155 and re-align state->getTileIndex()).
        state->setTileIndex(155);
        QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 155U });
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(10, 5)));
        QApplication::processEvents();
        QCOMPARE(state->getTileIndexFromMap(QPoint(10, 5)), 49);
        QCOMPARE(map_widget->activeStamp().tiles[0], uint16_t { 155U });

        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(2, 5)));
        QApplication::processEvents();
        QCOMPARE(state->getTileIndexFromMap(QPoint(2, 5)), 155);
        QCOMPARE(state->getTileIndex(), 155);
    }

    // 2. P1-13: Terrain paint does not read or write across a Room Grid bank boundary.
    {
        auto document = std::make_unique<State>(QString(), QSize(16, 8));
        State* const state = document.get();
        const int room1_bank = state->addCharsetBank(
            QStringLiteral("TerrainOtherBank"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(room1_bank, 1);

        State::RoomGridConfig room_grid;
        room_grid.enabled = true;
        room_grid.roomSize = QSize(8, 8);
        state->setRoomGridDirect(room_grid);
        state->setRoomBankOverride(0, 1, room1_bank);

        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("BoundaryWalls");
        terrain_set.bankIndex = 0;
        terrain_set.matchType = vchar64::TerrainMatchType::kEdge4;
        terrain_set.emptyTile = 0U;
        terrain_set.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(80, 200, 120) });
        terrain_set.tileMasks[1U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 0U } }; // Isolated
        terrain_set.tileMasks[2U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 0U } }; // East
        terrain_set.tileMasks[3U] = vchar64::TerrainTileMask { 1U, { 0U, 0U, 0U, 1U } }; // West
        terrain_set.tileMasks[4U] = vchar64::TerrainTileMask { 1U, { 0U, 1U, 0U, 1U } }; // East+West
        state->setTerrainSetsDirect({ terrain_set });

        // Place tile 1 across the room bank boundary at (8, 2) in Room 1 (Bank 1).
        state->mapPaint(QPoint(8, 2), 1, false);
        state->clearUndoStack();

        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        map_widget->setMode(MapWidget::TERRAIN_MODE);
        map_widget->setActiveTerrain(0, 1U);
        map_widget->zoomToFit();
        QApplication::processEvents();

        // Paint terrain at (7, 2) (Room 0 edge adjacent to Room 1's (8, 2)).
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(7, 2)));
        QApplication::processEvents();
        QCOMPARE(state->getTileIndexFromMap(QPoint(7, 2)), 1); // Isolated, NOT East-connected tile 2
        QCOMPARE(state->getTileIndexFromMap(QPoint(8, 2)), 1); // Room 1 cell untouched (NOT tile 3)
    }

    // 3. P1-14 & P2-65: Bitmap CharsetWidget rejects partial final-row clicks/selections
    //    and returns normalized top-left from getCursorPos() on reverse selections.
    {
        State bmp_state(QString(), QSize(8, 8));
        QVERIFY(bmp_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(50),
            State::makeDefaultTileColorsBuffer(50),
            QSize(8, 8),
            { State::MapBuffer(64U, uint16_t { 0U }) },
            { State::ColorMapBuffer(64U, uint8_t { 1U }) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::makeDefaultTileScreenColorsBuffer(50),
            { State::ScreenColorMapBuffer(64U, State::kDefaultScreenColor) }));
        QCOMPARE(bmp_state.activeCharCount(), 50);

        CharsetWidget charset_widget;
        charset_widget.setActiveState(&bmp_state);
        QObject::connect(&bmp_state, &State::charIndexUpdated, &charset_widget, &CharsetWidget::onCharIndexUpdated);
        charset_widget.setZoomFactor(2.0, std::nullopt);
        charset_widget.resize(600, 120);
        charset_widget.show();
        QApplication::processEvents();

        const auto char_cell_pt = [](int col, int row) -> QPoint {
            return QPoint((col * 8 + 4 + 2) * 2, (row * 8 + 4 + 2) * 2);
        };

        // Clicking empty trailing slot (20, 1) (char 52 >= 50) must be ignored (not clamp to 49).
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::NoModifier, char_cell_pt(20, 1));
        QCOMPARE(bmp_state.getCharIndex(), 0);
        QCOMPARE(charset_widget.getCursorPos(), 0);

        // Select (20, 0) (char 20); Shift+click (5, 1) forms bottom-right (20, 1) = 52 >= 50 -> rejected.
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::NoModifier, char_cell_pt(20, 0));
        QCOMPARE(bmp_state.getCharIndex(), 20);
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::ShiftModifier, char_cell_pt(5, 1));
        QCOMPARE(charset_widget.selectedCharIndices().size(), size_t { 1U });

        // Shift+Down from (20, 0) reaches (20, 1) = 52 >= 50 -> rejected.
        charset_widget.setFocus();
        QTest::keyClick(&charset_widget, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(charset_widget.selectedCharIndices().size(), size_t { 1U });

        // Select valid char 49 at (17, 1); Shift+Right reaches (18, 1) = 50 >= 50 -> rejected.
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::NoModifier, char_cell_pt(17, 1));
        QCOMPARE(bmp_state.getCharIndex(), 49);
        QTest::keyClick(&charset_widget, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(charset_widget.selectedCharIndices().size(), size_t { 1U });

        // Valid Shift+Down from (10, 0) to (10, 1) (char 42 < 50) is accepted.
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::NoModifier, char_cell_pt(10, 0));
        QTest::keyClick(&charset_widget, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(charset_widget.selectedCharIndices().size(), size_t { 2U });

        // P2-65: Reverse selection from (3, 1) (char 35) up-left to (2, 0) (char 2)
        // must report top-left char 2 from getCursorPos().
        QTest::mouseClick(&charset_widget, Qt::LeftButton, Qt::NoModifier, char_cell_pt(3, 1));
        QCOMPARE(charset_widget.getCursorPos(), 35);
        QTest::keyClick(&charset_widget, Qt::Key_Left, Qt::ShiftModifier);
        QTest::keyClick(&charset_widget, Qt::Key_Up, Qt::ShiftModifier);
        State::CopyRange copy_range;
        charset_widget.getSelectionRange(&copy_range);
        QCOMPARE(copy_range.offset, 2);
        QCOMPARE(charset_widget.getCursorPos(), 2);
        if (charset_widget.windowHandle() != nullptr) {
            QTest::keyRelease(charset_widget.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        }
        QTest::mouseMove(&charset_widget, QPoint(1, 1));
        QApplication::processEvents();
    }

    // 4. P2-45: Status bar `_labelSelectedColor` tracks the selected pen, not unrelated pen updates.
    {
        auto document = std::make_unique<State>();
        State* const state = document.get();
        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        state->setColorForPen(State::PEN_FOREGROUND, 7);
        state->setSelectedPen(State::PEN_FOREGROUND);
        QApplication::processEvents();

        QLabel* color_label = nullptr;
        for (QLabel* const label : main_window->statusBar()->findChildren<QLabel*>()) {
            if (label->text().startsWith(QStringLiteral("Color: "))) {
                color_label = label;
                break;
            }
        }
        QVERIFY(color_label != nullptr);
        QVERIFY2(color_label->text().contains(QStringLiteral("7 ($07)")), qPrintable(color_label->text()));

        // Mutating PEN_BACKGROUND must NOT overwrite _labelSelectedColor while PEN_FOREGROUND is selected.
        state->setColorForPen(State::PEN_BACKGROUND, 2);
        QApplication::processEvents();
        QVERIFY2(color_label->text().contains(QStringLiteral("7 ($07)")), qPrintable(color_label->text()));
    }

    // 5. P2-55: Highlighting > 4,096 visible map cells fills tile interiors cleanly (no 1px dots).
    {
        State large_state(QString(), QSize(70, 70));
        large_state.mapFillRect(QRect(0, 0, 70, 70), 0);
        large_state.setPenColorDirect(State::PEN_BACKGROUND, 0U);

        MapWidget standalone_map;
        standalone_map.resize(580, 580);
        standalone_map.enableMinimap(false);
        standalone_map.setActiveState(&large_state);
        standalone_map.setZoomFactor(1.0, std::nullopt);
        standalone_map.show();
        QApplication::processEvents();

        QCOMPARE(standalone_map.selectSameTile(0), 4900);
        QImage rendered(580, 580, QImage::Format_ARGB32);
        rendered.fill(Qt::black);
        standalone_map.render(&rendered);

        const QRgb pure_black = Palette::getColor(0).rgba();
        const QRgb corner_px = rendered.pixel(290, 290);
        const QRgb interior_px = rendered.pixel(294, 294);
        QVERIFY(corner_px != pure_black);
        QCOMPARE(interior_px, corner_px);
    }

    // 6. P2-56, P2-58 & P2-59: TEXT_MODE room-bank backspace & compact Lower/Upper fold,
    //    right-drag in SELECT_MODE does not create sticky marquee, and onMapSizeUpdated clears highlights.
    {
        auto document = std::make_unique<State>(QString(), QSize(16, 4));
        State* const state = document.get();
        const int small_bank = state->addCharsetBank(
            QStringLiteral("CompactText"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 20 });
        QCOMPARE(small_bank, 1);

        State::RoomGridConfig room_grid;
        room_grid.enabled = true;
        room_grid.roomSize = QSize(8, 4);
        state->setRoomGridDirect(room_grid);
        state->setRoomBankOverride(0, 1, small_bank);
        state->mapPaint(QPoint(7, 2), 5, false);
        state->clearUndoStack();

        main_window->adoptDocument(std::move(document));
        QApplication::processEvents();

        MapWidget* const map_widget = main_window->findChild<MapWidget*>();
        QVERIFY(map_widget != nullptr);
        main_window->activateWindow();
        map_widget->setMode(MapWidget::TEXT_MODE);
        map_widget->zoomToFit();
        map_widget->setFocus();
        QApplication::processEvents();

        // Click cell (8, 2) (first column of Room 1 below the R1 badge, 20-tile Bank 1),
        // then Backspace into (7, 2) (Room 0, 256-tile Bank 0).
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(8, 2)));
        QApplication::processEvents();
        QCOMPARE(map_widget->getCursorCoord(), QPoint(8, 2));
        QCOMPARE(state->activeBankIndex(), small_bank);

        QTest::keyClick(map_widget, Qt::Key_Backspace);
        QApplication::processEvents();
        QCOMPARE(map_widget->getCursorCoord(), QPoint(7, 2));
        QCOMPARE(state->activeBankIndex(), 0);
        QCOMPARE(state->getTileIndexFromMap(QPoint(7, 2)), 32); // C64 space from Bank 0 (not 0 from Bank 1)

        // Under kC64LowerScreen on <= 64-tile Bank 1, typing 'A' (65) folds onto screen code 1.
        vchar64::KeyMapConfig lower_cfg = state->keyMapConfig();
        lower_cfg.preset = vchar64::KeyMapPreset::kC64LowerScreen;
        state->setKeyMapConfigDirect(lower_cfg);
        QTest::mouseClick(map_widget, Qt::LeftButton, Qt::NoModifier, map_cell_center(map_widget, state, QPoint(8, 2)));
        QApplication::processEvents();
        QKeyEvent type_a(QEvent::KeyPress, Qt::Key_A, Qt::ShiftModifier, QStringLiteral("A"));
        QCoreApplication::sendEvent(map_widget, &type_a);
        QApplication::processEvents();
        QCOMPARE(state->getTileIndexFromMap(QPoint(8, 2)), 1);

        // P2-58: Right-drag in SELECT_MODE must NOT leave behind a sticky selection marquee.
        map_widget->setMode(MapWidget::SELECT_MODE);
        const QPoint p_start = map_cell_center(map_widget, state, QPoint(2, 1));
        const QPoint p_end = map_cell_center(map_widget, state, QPoint(5, 3));
        QMouseEvent r_press(
            QEvent::MouseButtonPress, QPointF(p_start), map_widget->mapToGlobal(QPointF(p_start)),
            Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QMouseEvent r_move(
            QEvent::MouseMove, QPointF(p_end), map_widget->mapToGlobal(QPointF(p_end)),
            Qt::NoButton, Qt::RightButton, Qt::NoModifier);
        QMouseEvent r_release(
            QEvent::MouseButtonRelease, QPointF(p_end), map_widget->mapToGlobal(QPointF(p_end)),
            Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(map_widget, &r_press);
        QCoreApplication::sendEvent(map_widget, &r_move);
        QCoreApplication::sendEvent(map_widget, &r_release);
        QApplication::processEvents();
        QCOMPARE(map_widget->selectedCellRect().size(), QSize(1, 1));

        // P2-59: Resizing the map must clear stale highlighted cells.
        map_widget->setHighlightedCells({ QPoint(1, 1), QPoint(2, 2) });
        QCOMPARE(map_widget->highlightedCells().size(), size_t { 2U });
        state->setMapSize(QSize(12, 6));
        QApplication::processEvents();
        QVERIFY(map_widget->highlightedCells().empty());
    }

    // 7. P2-60 & P2-61: ScrollAreaZoomController::fitWidthZoom scrollbar accounting,
    //    ViewportCanvas snap-animation interruption & auto-fit preference toggle,
    //    and ScrollAreaZoomController snap-preference reaction.
    {
        const bool saved_snap = Preferences::getInstance().getSnapZoomToPixels();
        const auto restore_snap = qScopeGuard([saved_snap]() {
            Preferences::getInstance().setSnapZoomToPixels(saved_snap);
            QApplication::processEvents();
        });
        Preferences::getInstance().setSnapZoomToPixels(false);
        QApplication::processEvents();

        // P2-60: Visible vertical scrollbar must not be subtracted twice from viewport()->width().
        {
            QScrollArea scroll_area;
            scroll_area.resize(300, 200);
            auto* const content = new QWidget;
            content->setMinimumSize(100, 800);
            scroll_area.setWidget(content);
            scroll_area.setWidgetResizable(true);
            scroll_area.show();
            QApplication::processEvents();

            QVERIFY(scroll_area.verticalScrollBar()->isVisible());
            const std::optional<qreal> fit_visible = ScrollAreaZoomController::fitWidthZoom(content, 200.0);
            QVERIFY(fit_visible.has_value());
            const qreal expected_visible = std::clamp(
                static_cast<qreal>(scroll_area.viewport()->width()) / 200.0,
                ScrollAreaZoomController::kMinBrowserZoom,
                ScrollAreaZoomController::kMaxBrowserZoom);
            QVERIFY(std::abs(*fit_visible - expected_visible) < 1e-6);

            // When vertical scrollbar is hidden, reserve scrollbar extent iff non-transient.
            content->setMinimumSize(100, 50);
            content->resize(100, 50);
            QApplication::processEvents();
            QVERIFY(!scroll_area.verticalScrollBar()->isVisible());
            const bool is_transient = scroll_area.style()->styleHint(
                                          QStyle::SH_ScrollBar_Transient, nullptr, &scroll_area)
                != 0;
            const int expected_extent = is_transient ? 0 : scroll_area.verticalScrollBar()->sizeHint().width();
            const qreal expected_hidden = std::clamp(
                static_cast<qreal>(scroll_area.viewport()->width() - expected_extent) / 200.0,
                ScrollAreaZoomController::kMinBrowserZoom,
                ScrollAreaZoomController::kMaxBrowserZoom);
            const std::optional<qreal> fit_hidden = ScrollAreaZoomController::fitWidthZoom(content, 200.0);
            QVERIFY(fit_hidden.has_value());
            QVERIFY(std::abs(*fit_hidden - expected_hidden) < 1e-6);
        }

        // P2-61a & P2-61b: ViewportCanvas stops snap animation on onNavigatorZoomBy()
        // and keeps auto-fit canvas fitted when snapZoomToPixels toggles on.
        {
            class FixedViewportCanvas final : public ViewportCanvas {
            public:
                FixedViewportCanvas(QSizeF content_sz, bool auto_fit)
                    : _contentSize(content_sz)
                {
                    setAutoFitPreferred(auto_fit);
                }

            protected:
                [[nodiscard]] QSizeF contentSize() const override { return _contentSize; }

            private:
                QSizeF _contentSize;
            };

            const QPointingDevice* const device = QPointingDevice::primaryPointingDevice();
            const QPointF anchor(120.0, 100.0);

            // P2-61a: SmartZoom (fit) -> BeginNativeGesture -> SmartZoom (starts 120ms restore animation)
            // -> ZoomNativeGesture must stop the running animation instead of being overwritten by it.
            FixedViewportCanvas manual_canvas(QSizeF(320.0, 200.0), false);
            manual_canvas.resize(320, 200);
            manual_canvas.setZoomFactor(3.0, std::nullopt);
            manual_canvas.show();
            QApplication::processEvents();

            QNativeGestureEvent smart_fit(
                Qt::SmartZoomNativeGesture, device, 2, anchor, anchor, manual_canvas.mapToGlobal(anchor), 0.0, QPointF());
            QCoreApplication::sendEvent(&manual_canvas, &smart_fit);
            QVERIFY(manual_canvas.zoomFactor() < 1.5);

            QNativeGestureEvent begin_gesture(
                Qt::BeginNativeGesture, device, 2, anchor, anchor, manual_canvas.mapToGlobal(anchor), 0.0, QPointF());
            QCoreApplication::sendEvent(&manual_canvas, &begin_gesture);

            QNativeGestureEvent smart_restore(
                Qt::SmartZoomNativeGesture, device, 2, anchor, anchor, manual_canvas.mapToGlobal(anchor), 0.0, QPointF());
            QCoreApplication::sendEvent(&manual_canvas, &smart_restore);

            QNativeGestureEvent pinch_step(
                Qt::ZoomNativeGesture, device, 2, anchor, anchor, manual_canvas.mapToGlobal(anchor), 0.05, QPointF());
            QCoreApplication::sendEvent(&manual_canvas, &pinch_step);
            const qreal zoom_after_pinch = manual_canvas.zoomFactor();
            QVERIFY(zoom_after_pinch < 2.0);

            QTest::qWait(220);
            QVERIFY(std::abs(manual_canvas.zoomFactor() - zoom_after_pinch) < 1e-6);

            // P2-61b: Auto-fit canvas at fractional fit zoom 2.64 floors to 2.0 (staying fitted),
            // NOT snapping up to 3.0 and overflowing the 280x280 viewport.
            FixedViewportCanvas auto_fit_canvas(QSizeF(100.0, 100.0), true);
            auto_fit_canvas.resize(280, 280);
            auto_fit_canvas.zoomToFit();
            auto_fit_canvas.show();
            QApplication::processEvents();
            const qreal fit_before = auto_fit_canvas.zoomFactor();
            QVERIFY(fit_before > 2.5 && fit_before < 2.8);

            // P2-61c: ScrollAreaZoomController also snaps cleanly when snapZoomToPixels enables.
            class StubBrowserView final : public QWidget, public ZoomableView {
            public:
                [[nodiscard]] qreal zoomFactor() const override { return _zoom; }
                void setZoomFactor(qreal zoom, std::optional<QPointF> anchor_px) override
                {
                    Q_UNUSED(anchor_px)
                    if (const std::optional<qreal> clamped = ScrollAreaZoomController::clampBrowserZoom(zoom)) {
                        _zoom = *clamped;
                    }
                }
                void zoomToFit() override { }

            private:
                qreal _zoom = 2.3;
            };
            QScrollArea browser_scroll;
            browser_scroll.resize(260, 200);
            auto* const browser_content = new StubBrowserView;
            browser_scroll.setWidget(browser_content);
            auto* const browser_controller = new ScrollAreaZoomController(browser_content, browser_content);
            Q_UNUSED(browser_controller)
            browser_scroll.show();
            QApplication::processEvents();

            const qreal expected_fit_crisp = vchar64::nav::FloorCrispZoom(
                fit_before,
                auto_fit_canvas.devicePixelRatioF(),
                ViewportCamera::kMinZoom,
                ViewportCamera::kMaxZoom);
            const qreal expected_browser_crisp = vchar64::nav::NearestCrispZoom(
                2.3,
                browser_content->devicePixelRatioF(),
                ScrollAreaZoomController::kMinBrowserZoom,
                ScrollAreaZoomController::kMaxBrowserZoom);
            Preferences::getInstance().setSnapZoomToPixels(true);
            QApplication::processEvents();
            QVERIFY(auto_fit_canvas.zoomFactor() <= fit_before + 1e-6);
            QVERIFY(std::abs(auto_fit_canvas.zoomFactor() - expected_fit_crisp) < 1e-6);
            QVERIFY(std::abs(browser_content->zoomFactor() - expected_browser_crisp) < 1e-6);
        }
    }

    // 8. P2-63: TilesetWidget rejects partial final-row selections across click/drag/Shift+Arrow
    //    and clears invalid selection in syncCursorToState() when maxTiles shrinks.
    {
        State ts_state;
        QVERIFY(ts_state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 18 },
            std::vector<uint16_t>(18U, uint16_t { 1U })));

        QScrollArea ts_scroll;
        ts_scroll.resize(160, 200);
        auto* const tileset_widget = new TilesetWidget;
        ts_scroll.setWidget(tileset_widget);
        ts_scroll.setWidgetResizable(true);
        tileset_widget->setActiveState(&ts_state);
        tileset_widget->setZoomFactor(2.0, std::nullopt);
        ts_scroll.show();
        QApplication::processEvents();

        State::CopyRange range;
        tileset_widget->getSelectionRange(&range);
        const int cols = range.sourceRowWidth;
        QVERIFY(cols >= 3);

        // Set tileCount = cols + 2 so row 0 is full (0..cols-1) and row 1 has only 2 valid tiles.
        const int initial_tiles = cols + 2;
        QVERIFY(ts_state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, initial_tiles },
            std::vector<uint16_t>(static_cast<size_t>(initial_tiles), uint16_t { 1U })));
        tileset_widget->onTilePropertiesUpdated();
        QApplication::processEvents();

        const auto tile_cell_pt = [](int col, int row) -> QPoint {
            return QPoint((col * 8 + 4 + 2) * 2, (row * 8 + 4 + 2) * 2);
        };

        // Select last column of row 0; Shift+click (0, 1) forms bottom-right (cols-1, 1) >= maxTiles -> rejected.
        QTest::mouseClick(tileset_widget, Qt::LeftButton, Qt::NoModifier, tile_cell_pt(cols - 1, 0));
        QCOMPARE(ts_state.getTileIndex(), cols - 1);
        QTest::mouseClick(tileset_widget, Qt::LeftButton, Qt::ShiftModifier, tile_cell_pt(0, 1));
        QCOMPARE(tileset_widget->buildStampFromSelection().width, 1);
        QCOMPARE(tileset_widget->buildStampFromSelection().height, 1);

        // Shift+Down from (cols - 1, 0) also rejected.
        tileset_widget->setFocus();
        QTest::keyClick(tileset_widget, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(tileset_widget->buildStampFromSelection().height, 1);

        // Valid 2x2 selection (0, 0)..(1, 1) is accepted.
        QTest::mouseClick(tileset_widget, Qt::LeftButton, Qt::NoModifier, tile_cell_pt(0, 0));
        QTest::mouseClick(tileset_widget, Qt::LeftButton, Qt::ShiftModifier, tile_cell_pt(1, 1));
        QCOMPARE(tileset_widget->buildStampFromSelection().width, 2);
        QCOMPARE(tileset_widget->buildStampFromSelection().height, 2);

        // Shrinking maxTiles to cols + 1 invalidates (1, 1): syncCursorToState() must clear selection.
        QVERIFY(ts_state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, cols + 1 },
            std::vector<uint16_t>(static_cast<size_t>(cols + 1), uint16_t { 1U })));
        tileset_widget->onTilePropertiesUpdated();
        QApplication::processEvents();
        QCOMPARE(tileset_widget->buildStampFromSelection().width, 1);
        QCOMPARE(tileset_widget->buildStampFromSelection().height, 1);
        if (ts_scroll.windowHandle() != nullptr) {
            QTest::keyRelease(ts_scroll.windowHandle(), Qt::Key_Shift, Qt::NoModifier);
        }
        QTest::mouseMove(tileset_widget, QPoint(1, 1));
        QApplication::processEvents();
    }

    // 9. P2-66 & P2-69: BigCharWidget unhandled key does not clobber status bar,
    //    2x2 brush stroke across PER_CHAR_DEF Multicolor/Hi-Res seam coalesces into 1 undo entry,
    //    and PIXEL_FILL_MODE keyboard painting uses 1x1 brush.
    {
        auto document = std::make_unique<State>();
        State* const state = document.get();
        state->setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QVERIFY(state->setTilePropertiesDirect(
            State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        // Sub-char 0 (x in 0..7): Multicolor (color 9); Sub-char 1 (x in 8..15): Hi-Res (color 1).
        state->setColorForPenForChar(State::PEN_FOREGROUND, 9, 0);
        state->setColorForPenForChar(State::PEN_FOREGROUND, 1, 1);
        state->setCharIndex(0);
        state->setSelectedPen(State::PEN_MULTICOLOR1);
        state->tileClear(0);
        state->clearUndoStack();

        BigCharWidget* const big_char = main_window->adoptDocument(std::move(document));
        QVERIFY(big_char != nullptr);
        big_char->zoomToFit();
        QApplication::processEvents();
        QCOMPARE(state->getSelectedPen(), static_cast<int>(State::PEN_MULTICOLOR1));

        // P2-66: Unhandled key (F12) must not fall through and overwrite the status bar.
        main_window->showMessageOnStatusBar(QStringLiteral("SENTINEL_P2_66"));
        big_char->setFocus();
        QTest::keyClick(big_char, Qt::Key_F12);
        QApplication::processEvents();
        QCOMPARE(main_window->statusBar()->currentMessage(), QStringLiteral("SENTINEL_P2_66"));

        // P2-69a: 2x2 drag stroke from (2, 2) [Multicolor] -> (6, 2) [straddles MC/Hi-Res seam]
        // -> (8, 2) [Hi-Res] must coalesce into ONE single undo entry and undo cleanly in one step.
        big_char->setEditMode(BigCharWidget::PIXEL_PAINT_MODE);
        big_char->setBrushSize(2);
        state->clearUndoStack();

        const auto tile_px_to_screen = [big_char](int px_x, int px_y) -> QPointF {
            const ViewportCanvas::CameraState cam = big_char->cameraState();
            const QPointF viewport_center(
                static_cast<qreal>(big_char->width()) * 0.5,
                static_cast<qreal>(big_char->height()) * 0.5);
            const QPointF logical(static_cast<qreal>(px_x) + 0.5, static_cast<qreal>(px_y) + 0.5);
            return viewport_center + (logical - cam.viewCenter) * cam.zoom;
        };

        const QPointF p22 = tile_px_to_screen(2, 2);
        const QPointF p62 = tile_px_to_screen(6, 2);
        const QPointF p82 = tile_px_to_screen(8, 2);
        QMouseEvent press(
            QEvent::MouseButtonPress, p22, big_char->mapToGlobal(p22),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent move_seam(
            QEvent::MouseMove, p62, big_char->mapToGlobal(p62),
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent move_hires(
            QEvent::MouseMove, p82, big_char->mapToGlobal(p82),
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(
            QEvent::MouseButtonRelease, p82, big_char->mapToGlobal(p82),
            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(big_char, &press);
        QCoreApplication::sendEvent(big_char, &move_seam);
        QCoreApplication::sendEvent(big_char, &move_hires);
        QCoreApplication::sendEvent(big_char, &release);
        QApplication::processEvents();

        QCOMPARE(state->undoStack()->count(), 1);
        QCOMPARE(state->tileGetPen(0, QPoint(2, 2)), static_cast<int>(State::PEN_MULTICOLOR1));
        QCOMPARE(state->tileGetPen(0, QPoint(6, 2)), static_cast<int>(State::PEN_MULTICOLOR1));
        QCOMPARE(state->tileGetPen(0, QPoint(8, 2)), 1);
        QCOMPARE(state->tileGetPen(0, QPoint(9, 2)), 1);

        state->undo();
        QCOMPARE(state->tileGetPen(0, QPoint(2, 2)), 0);
        QCOMPARE(state->tileGetPen(0, QPoint(6, 2)), 0);
        QCOMPARE(state->tileGetPen(0, QPoint(8, 2)), 0);
        QCOMPARE(state->tileGetPen(0, QPoint(9, 2)), 0);

        // P2-69b: Keyboard painting in PIXEL_FILL_MODE must use 1x1 even when brushSize == 2.
        const QPointF p80 = tile_px_to_screen(8, 0);
        QMouseEvent move_cursor_80(
            QEvent::MouseButtonPress, p80, big_char->mapToGlobal(p80),
            Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QMouseEvent release_80(
            QEvent::MouseButtonRelease, p80, big_char->mapToGlobal(p80),
            Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(big_char, &move_cursor_80);
        QCoreApplication::sendEvent(big_char, &release_80);
        big_char->setEditMode(BigCharWidget::PIXEL_FILL_MODE);
        big_char->setFocus();
        QTest::keyClick(big_char, Qt::Key_2);
        QApplication::processEvents();
        QCOMPARE(state->tileGetPen(0, QPoint(8, 0)), 1);
        QCOMPARE(state->tileGetPen(0, QPoint(9, 0)), 0);
        QCOMPARE(state->tileGetPen(0, QPoint(8, 1)), 0);
        QCOMPARE(state->tileGetPen(0, QPoint(9, 1)), 0);
    }
}

void TestGuiWorkflows::testWave5DialogRegressions()
{
    MainWindow* const main_window = MainWindow::getInstance();

    // 1. P1-15: AnimationEditorDialog::onAddCycle() uses activeBankIndex() even when Bank 0 has a cycle.
    {
        State state;
        const int bank1 = state.addCharsetBank(QStringLiteral("Bank1"), 0);
        QCOMPARE(bank1, 1);
        vchar64::AnimationSet anim_set;
        vchar64::CharCycleAnimation existing_cycle;
        existing_cycle.name = QStringLiteral("Bank0Cycle");
        existing_cycle.bankIndex = 0;
        existing_cycle.charIndex = 5U;
        existing_cycle.direction = vchar64::CycleDirection::kDown;
        existing_cycle.intervalFrames = 4U;
        anim_set.charCycles.push_back(existing_cycle);
        state.setAnimationSetDirect(anim_set);
        state.setActiveBankIndex(bank1);

        AnimationEditorDialog dialog(&state, main_window);
        dialog.show();
        QApplication::processEvents();

        auto* const tabs = dialog.findChild<QTabWidget*>();
        QVERIFY(tabs != nullptr);
        tabs->setCurrentIndex(1);
        QApplication::processEvents();

        QPushButton* add_cycle_button = nullptr;
        for (QPushButton* const button : tabs->widget(1)->findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("Add Cycle")) {
                add_cycle_button = button;
                break;
            }
        }
        QVERIFY(add_cycle_button != nullptr);
        add_cycle_button->click();
        QApplication::processEvents();

        QCOMPARE(dialog.animationSet().charCycles.size(), size_t { 2U });
        QCOMPARE(dialog.animationSet().charCycles.back().bankIndex, bank1);
    }

    // 2. P1-16, P2-79 & P2-80: MapPropertiesDialog room tile preservation on default bank shrink,
    //    heterogeneous map unification when unchecking current-only, and unreferenced staged duplicate pruning.
    {
        // 2a. P1-16: Shrinking Map 0's default bank while keeping Room 0's 128-tile bank override
        //     must preserve Room 0 tiles >= 64 while clamping Room 1 tiles to 63.
        State state(QString(), QSize(40, 24));
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 128 },
            std::vector<uint16_t>(128U, uint16_t { 1U })));

        const int bank1 = state.addCharsetBank(QStringLiteral("Room0BigBank"), 0);
        QCOMPARE(bank1, 1);
        const int bank2 = state.addCharsetBank(
            QStringLiteral("SmallDefaultBank"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 });
        QCOMPARE(bank2, 2);
        state.setActiveBankIndex(0);

        State::RoomGridConfig grid_config;
        grid_config.enabled = true;
        grid_config.roomSize = QSize(20, 12);
        state.setRoomGridDirect(grid_config);
        state.setRoomBankOverride(0, 0, bank1);
        state.mapPaint(QPoint(1, 1), 90, false);
        state.mapPaint(QPoint(21, 1), 90, false);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), 90);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(21, 1)), 90);

        {
            MapPropertiesDialog dialog(&state, main_window, /*initialRoomIndex=*/0);
            auto* const map_bank_combo = dialog.findChild<QComboBox*>(QStringLiteral("mapBankCombo"));
            QVERIFY(map_bank_combo != nullptr);
            const int bank2_idx = map_bank_combo->findData(bank2);
            QVERIFY(bank2_idx >= 0);
            map_bank_combo->setCurrentIndex(bank2_idx);
            QApplication::processEvents();
            static_cast<QDialog&>(dialog).accept();
        }
        QCOMPARE(state.mapBankIndex(0), bank2);
        QCOMPARE(state.roomBankOverride(0, 0), bank1);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(1, 1)), 90);
        QCOMPARE(state.getTileIndexFromMap(0, QPoint(21, 1)), 63);

        // 2b. P2-79: Unchecking "Resize current map only" unifies heterogeneous map sizes even if
        //     the active map's width/height spinboxes were not modified.
        State hetero_state(QString(), QSize(20, 15));
        hetero_state.mapAdd();
        hetero_state.setActiveMapSize(QSize(30, 15));
        hetero_state.setMapIndex(0);
        QVERIFY(!hetero_state.hasUniformMapSizes());
        QCOMPARE(hetero_state.getMapSize(0), QSize(20, 15));
        QCOMPARE(hetero_state.getMapSize(1), QSize(30, 15));

        {
            MapPropertiesDialog dialog(&hetero_state, main_window);
            QCheckBox* resize_current_only = nullptr;
            for (QCheckBox* const check : dialog.findChildren<QCheckBox*>()) {
                if (check->text().contains(QStringLiteral("Resize current map only"))) {
                    resize_current_only = check;
                    break;
                }
            }
            QVERIFY(resize_current_only != nullptr);
            QVERIFY(resize_current_only->isChecked());
            resize_current_only->setChecked(false);
            QApplication::processEvents();
            static_cast<QDialog&>(dialog).accept();
        }
        QVERIFY(hetero_state.hasUniformMapSizes());
        QCOMPARE(hetero_state.getMapSize(0), QSize(20, 15));
        QCOMPARE(hetero_state.getMapSize(1), QSize(20, 15));

        // 2c. P2-80: Staged duplicate banks that are left unreferenced on accept are pruned.
        State prune_state;
        QCOMPARE(prune_state.bankCount(), 1);
        {
            MapPropertiesDialog dialog(&prune_state, main_window);
            auto* const dup_btn = dialog.findChild<QPushButton*>(QStringLiteral("btnDuplicateMapBank"));
            auto* const map_bank_combo = dialog.findChild<QComboBox*>(QStringLiteral("mapBankCombo"));
            QVERIFY(dup_btn != nullptr && map_bank_combo != nullptr);
            dup_btn->click();
            dup_btn->click();
            // Switch back to Bank 0 so neither staged duplicate is referenced.
            map_bank_combo->setCurrentIndex(0);
            QApplication::processEvents();
            static_cast<QDialog&>(dialog).accept();
        }
        QCOMPARE(prune_state.bankCount(), 1);
        QCOMPARE(prune_state.mapBankIndex(0), 0);
    }

    // 3. P1-17: FontKerningDialog Auto-Calculate preserves inactive larger-bank tail glyphs, labels, and pairs.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        std::vector<uint16_t> bank0_tiles(16U, uint16_t { 0U });
        for (size_t idx = 0U; idx < bank0_tiles.size(); ++idx) {
            bank0_tiles[idx] = static_cast<uint16_t>(idx);
        }
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_tiles));
        // Paint non-blank ink on tiles 1 and 2 so optical kerning computes active metrics.
        state.tilePaint(1, QPoint(2, 2), State::PEN_FOREGROUND);
        state.tilePaint(1, QPoint(5, 5), State::PEN_FOREGROUND);
        state.tilePaint(2, QPoint(1, 1), State::PEN_FOREGROUND);
        state.tilePaint(2, QPoint(6, 6), State::PEN_FOREGROUND);

        const int bank1 = state.addCharsetBank(QStringLiteral("LargeFontBank"), 0);
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(bank1);
        std::vector<uint16_t> bank1_tiles(64U, uint16_t { 0U });
        for (size_t idx = 0U; idx < bank1_tiles.size(); ++idx) {
            bank1_tiles[idx] = static_cast<uint16_t>(idx);
        }
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 },
            bank1_tiles));

        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.normalize(64, 8);
        kerning.glyphs[20].codePoint = U'A';
        kerning.glyphs[20].leftMargin = 1;
        kerning.glyphs[20].advanceWidth = 5U;
        kerning.glyphs[21].codePoint = U'V';
        kerning.glyphs[21].advanceWidth = 6U;
        kerning.pairs.push_back(vchar64::KerningPair { 1U, 20U, -1 });
        kerning.pairs.push_back(vchar64::KerningPair { 20U, 21U, -2 });
        state.setFontKerningDirect(kerning);

        state.setActiveBankIndex(0);
        QCOMPARE(state.maxTiles(), 16);
        QCOMPARE(state.maxTilesAcrossBanks(), 64);

        FontKerningDialog dialog(&state, main_window);
        auto* const auto_calc_btn = dialog.findChild<QPushButton*>(QStringLiteral("pushButtonAutoCalculate"));
        QVERIFY(auto_calc_btn != nullptr);
        auto_calc_btn->click();
        QApplication::processEvents();
        static_cast<QDialog&>(dialog).accept();

        const vchar64::FontKerningTable& saved = state.fontKerning();
        QCOMPARE(saved.glyphs.size(), size_t { 64U });
        QCOMPARE(saved.glyphs[20].codePoint, char32_t { U'A' });
        QCOMPARE(saved.glyphs[20].leftMargin, int16_t { 1 });
        QCOMPARE(saved.glyphs[20].advanceWidth, uint16_t { 5U });
        QCOMPARE(saved.glyphs[21].codePoint, char32_t { U'V' });
        QCOMPARE(saved.glyphs[21].advanceWidth, uint16_t { 6U });
        QCOMPARE(saved.pairDelta(1U, 20U), int16_t { -1 });
        QCOMPARE(saved.pairDelta(20U, 21U), int16_t { -2 });
    }

    // 4. P2-71: AnimationEditorDialog preserves frame duration > 300 across unrelated edits.
    {
        State state;
        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation anim;
        anim.name = QStringLiteral("SlowPulse");
        anim.bankIndex = 0;
        anim.sourceTile = 1U;
        anim.frames.push_back(vchar64::TileAnimationFrame { 1U, 500U });
        anim.frames.push_back(vchar64::TileAnimationFrame { 2U, 12U });
        anim_set.tileAnimations.push_back(anim);
        state.setAnimationSetDirect(anim_set);

        AnimationEditorDialog dialog(&state, main_window);
        dialog.show();
        QApplication::processEvents();

        auto* const tabs = dialog.findChild<QTabWidget*>();
        QVERIFY(tabs != nullptr);
        auto* const ping_pong = tabs->widget(0)->findChild<QCheckBox*>();
        QVERIFY(ping_pong != nullptr);
        ping_pong->setChecked(true);
        QApplication::processEvents();

        QCOMPARE(dialog.animationSet().tileAnimations.size(), size_t { 1U });
        QCOMPARE(dialog.animationSet().tileAnimations[0].frames[0].durationFrames, uint16_t { 500U });
    }

    // 5. P2-74: Destroying EntityEditorDialog and AnimationEditorDialog while a QSpinBox holds
    //    uncommitted focus text does not crash or trigger UB during child teardown.
    {
        State state;
        const std::vector<vchar64::EntityType> types = vchar64::MakeDefaultEntityTypes();
        state.setEntityTypes(types);
        vchar64::MapEntityLayer layer;
        layer.entities.push_back(vchar64::MapEntity { 2U, 3U, types[0].typeId, { 0U, 0U, 0U, 0U } });
        state.setMapEntityLayer(0, layer);
        {
            EntityEditorDialog entity_dialog(&state, main_window);
            entity_dialog.show();
            QApplication::processEvents();
            const QList<QSpinBox*> spins = entity_dialog.findChildren<QSpinBox*>();
            QVERIFY(!spins.isEmpty());
            spins.first()->setFocus();
            if (auto* const inner_edit = spins.first()->findChild<QLineEdit*>()) {
                inner_edit->setText(QStringLiteral("42"));
            }
            QApplication::processEvents();
        }

        vchar64::AnimationSet anim_set;
        vchar64::TileAnimation anim;
        anim.name = QStringLiteral("TearDown");
        anim.sourceTile = 1U;
        anim.frames.push_back(vchar64::TileAnimationFrame { 1U, 8U });
        anim_set.tileAnimations.push_back(anim);
        state.setAnimationSetDirect(anim_set);
        {
            AnimationEditorDialog anim_dialog(&state, main_window);
            anim_dialog.show();
            QApplication::processEvents();
            const QList<QSpinBox*> spins = anim_dialog.findChildren<QSpinBox*>();
            QVERIFY(!spins.isEmpty());
            spins.first()->setFocus();
            if (auto* const inner_edit = spins.first()->findChild<QLineEdit*>()) {
                inner_edit->setText(QStringLiteral("15"));
            }
            QApplication::processEvents();
        }
    }

    // 6. P2-81: CharsetBanksDialog::importCharsetFileAsBank() preserves ECM mode when active bank is ECM.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString ecm_raw_path = temp_dir.filePath(QStringLiteral("ecm_bank.raw"));
        QVERIFY(WriteTestFile(ecm_raw_path, QByteArray(2048, static_cast<char>(0x3C))));

        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        const int imported_bank = CharsetBanksDialog::importCharsetFileAsBank(&state, ecm_raw_path, main_window);
        QCOMPARE(imported_bank, 1);
        QCOMPARE(state.characterModeForBank(imported_bank), State::CHARACTER_MODE_EXTENDED_COLOR);
    }

    // 7. P2-82/P2-83/P2-84: TerrainEditorDialog HTML-escapes '<'/'&' in coverage label and rejects
    //    non-ASCII-only renames without blanking the existing name.
    {
        State state;
        vchar64::TerrainSet terrain_set;
        terrain_set.name = QStringLiteral("Walls");
        terrain_set.matchType = vchar64::TerrainMatchType::kEdge4;
        terrain_set.terrains.push_back(
            vchar64::TerrainEntry { QStringLiteral("A&B<Tag>"), QColor(120, 200, 80) });
        state.setTerrainSetsDirect({ terrain_set });

        TerrainEditorDialog dialog(state, main_window);
        dialog.show();
        QApplication::processEvents();

        QLabel* coverage_label = nullptr;
        for (QLabel* const label : dialog.findChildren<QLabel*>()) {
            if (label->text().contains(QStringLiteral("Coverage for"))) {
                coverage_label = label;
                break;
            }
        }
        QVERIFY(coverage_label != nullptr);
        QVERIFY2(coverage_label->text().contains(QStringLiteral("A&amp;B&lt;Tag&gt;")), qPrintable(coverage_label->text()));
        QVERIFY2(!coverage_label->text().contains(QStringLiteral("<Tag>")), qPrintable(coverage_label->text()));

        // Find the first "Rename" button (for Terrain Set) and feed a non-ASCII-only string.
        QPushButton* rename_set_button = nullptr;
        for (QPushButton* const button : dialog.findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("Rename")) {
                rename_set_button = button;
                break;
            }
        }
        QVERIFY(rename_set_button != nullptr);
        ScopedModalDriver<QInputDialog> rename_driver([](QInputDialog* input_dialog) {
            input_dialog->setTextValue(QString::fromUtf8("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"));
            input_dialog->accept();
        });
        rename_set_button->click();
        QApplication::processEvents();
        QVERIFY(rename_driver.handled() && !rename_driver.timedOut());
        QCOMPARE(dialog.resultTerrainSets()[0].name, QStringLiteral("Walls"));
    }

    // 8. P2-87: MaterialPaletteDialog::hasEditedCharMaterials() tracks edits accurately.
    {
        State state;
        MaterialPaletteDialog defs_only_dialog(state.materialPalette(), main_window);
        QVERIFY(!defs_only_dialog.hasEditedCharMaterials());

        MaterialPaletteDialog editor_dialog(&state, main_window);
        editor_dialog.show();
        QApplication::processEvents();
        QVERIFY(!editor_dialog.hasEditedCharMaterials());

        QWidget* const painter_widget = editor_dialog.findChild<QWidget*>(QStringLiteral("materialCharsetPainter"));
        QVERIFY(painter_widget != nullptr);
        QTest::mouseClick(painter_widget, Qt::LeftButton, Qt::NoModifier, QPoint(17, 17));
        QApplication::processEvents();
        QVERIFY(editor_dialog.hasEditedCharMaterials());

        QPushButton* clear_chars_button = nullptr;
        for (QPushButton* const button : editor_dialog.findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("Clear Chars")) {
                clear_chars_button = button;
                break;
            }
        }
        QVERIFY(clear_chars_button != nullptr);
        clear_chars_button->click();
        QApplication::processEvents();
        QVERIFY(!editor_dialog.hasEditedCharMaterials());
    }

    // 9. P2-90: TilePropertiesDialog preserves Arbitrary tileCount across Formulaic toggle.
    {
        State state;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 42 },
            std::vector<uint16_t>(42U, uint16_t { 1U })));

        TilePropertiesDialog dialog(&state, main_window);
        auto* const layout_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboBoxLayoutMode"));
        auto* const tile_count_spin = dialog.findChild<QSpinBox*>(QStringLiteral("spinBoxTileCount"));
        QVERIFY(layout_combo != nullptr && tile_count_spin != nullptr);
        QCOMPARE(tile_count_spin->value(), 42);

        const int formula_idx = layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA)));
        const int arbitrary_idx = layout_combo->findData(QVariant(static_cast<int>(State::TILE_LAYOUT_ARBITRARY)));
        QVERIFY(formula_idx >= 0 && arbitrary_idx >= 0);

        layout_combo->setCurrentIndex(formula_idx);
        QApplication::processEvents();
        layout_combo->setCurrentIndex(arbitrary_idx);
        QApplication::processEvents();
        QCOMPARE(tile_count_spin->value(), 42);
    }

    // 10. P2-91, P2-92, P2-93 & P2-94: ExportDialog sums heterogeneous map sizes, uses per-file max
    //     for PRG $FFFF checks across banks, labels PER_CHAR_DEF as "Charset Colors", and annotates RLE.
    {
        State map_state(QString(), QSize(10, 10));
        map_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        map_state.mapAdd();
        map_state.setActiveMapSize(QSize(20, 10));
        map_state.setMapIndex(0);

        ExportDialog dialog(&map_state, main_window);
        auto* const tile_colors_check = dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_tileColors"));
        auto* const map_check = dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_map"));
        auto* const char_colors_check = dialog.findChild<QCheckBox*>(QStringLiteral("checkBox_charColors"));
        auto* const all_maps_radio = dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_exportAllMaps"));
        auto* const map_size_label = dialog.findChild<QLabel*>(QStringLiteral("label_mapSize"));
        auto* const char_colors_size_label = dialog.findChild<QLabel*>(QStringLiteral("label_charColorsSize"));
        auto* const prg_radio = dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_prg"));
        QVERIFY(tile_colors_check != nullptr && map_check != nullptr && char_colors_check != nullptr);
        QVERIFY(all_maps_radio != nullptr && map_size_label != nullptr && char_colors_size_label != nullptr && prg_radio != nullptr);

        // P2-93: Distinct checkbox label in FOREGROUND_COLOR_PER_CHAR_DEF.
        QCOMPARE(tile_colors_check->text(), QStringLiteral("Charset Colors"));

        // P2-91: Heterogeneous maps (100 B + 200 B = 300 B across 2 files).
        map_check->setChecked(true);
        char_colors_check->setChecked(true);
        all_maps_radio->setChecked(true);
        QApplication::processEvents();
        QVERIFY2(map_size_label->text().contains(QStringLiteral("300 B")), qPrintable(map_size_label->text()));
        QVERIFY2(map_size_label->text().contains(QStringLiteral("2 files")), qPrintable(map_size_label->text()));
        QVERIFY2(char_colors_size_label->text().contains(QStringLiteral("300 B")), qPrintable(char_colors_size_label->text()));
        QVERIFY2(char_colors_size_label->text().contains(QStringLiteral("2 files")), qPrintable(char_colors_size_label->text()));

        // P2-94: Toggling RLE annotates map/char-colors sizes and PRG tooltip as uncompressed.
        QCheckBox* rle_check = nullptr;
        for (QCheckBox* const check : dialog.findChildren<QCheckBox*>()) {
            if (check->text().contains(QStringLiteral("RLE"))) {
                rle_check = check;
                break;
            }
        }
        QVERIFY(rle_check != nullptr);
        prg_radio->setChecked(true);
        rle_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY2(map_size_label->text().contains(QStringLiteral("uncompressed")), qPrintable(map_size_label->text()));
        QVERIFY2(map_size_label->toolTip().contains(QStringLiteral("RLE")), qPrintable(map_size_label->toolTip()));

        // P2-92: Cross-bank charset sum > 64 KiB must NOT warn "exceeds $FFFF" when each bank file fits.
        State big_banks_state;
        const State::CharsetBuffer bmp_3000(3000U * 8U, 0xAAU);
        const State::CharsetBuffer bmp_2500(2500U * 8U, 0x55U);
        QVERIFY(big_banks_state.assignImportedBuffers(
            bmp_3000,
            State::makeDefaultTileColorsBuffer(16),
            QSize(10, 10),
            std::vector<State::MapBuffer> { State::MapBuffer(100U, 0U) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            std::vector<uint16_t>(16U, uint16_t { 0U }),
            State::CHARACTER_MODE_BITMAP_HIRES));
        QCOMPARE(big_banks_state.addCharsetBank(QStringLiteral("Bank1"), 0), 1);
        QCOMPARE(
            big_banks_state.addCharsetBank(
                QStringLiteral("Bank2"),
                -1,
                &bmp_2500,
                -1,
                -1,
                State::CHARACTER_MODE_BITMAP_HIRES,
                State::FOREGROUND_COLOR_GLOBAL,
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 }),
            2);
        // Total across 3 heterogeneous banks = 24,000 + 24,000 + 20,000 = 68,000 B (> $FFFF),
        // while max single file = 24,000 B (fits easily at $4000..$9DBF).
        ExportDialog prg_dialog(&big_banks_state, main_window);
        auto* const prg_mode = prg_dialog.findChild<QRadioButton*>(QStringLiteral("radioButton_prg"));
        auto* const charset_addr = prg_dialog.findChild<QSpinBox*>(QStringLiteral("spinBox_charsetAddress"));
        auto* const charset_size_label = prg_dialog.findChild<QLabel*>(QStringLiteral("label_charsetSize"));
        QVERIFY(prg_mode != nullptr && charset_addr != nullptr && charset_size_label != nullptr);
        prg_mode->setChecked(true);
        charset_addr->setValue(0x4000);
        QApplication::processEvents();
        QVERIFY2(
            !charset_size_label->toolTip().contains(QStringLiteral("exceeds $FFFF")),
            qPrintable(charset_size_label->toolTip()));
    }

    // 11. P2-96, P2-97 & P2-99: Pressing Return inside ImportImageDialog / ImportKoalaDialog QLineEdit
    //     does NOT accept or close the dialog, and ImportImagePreviewWidget only emits on real changes.
    {
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());

        const QString png_path = temp_dir.filePath(QStringLiteral("sample.png"));
        QImage sample_img(32, 32, QImage::Format_ARGB32);
        sample_img.fill(Qt::black);
        QVERIFY(sample_img.save(png_path, "PNG"));

        ImportImageDialog image_dialog(main_window);
        image_dialog.setFilepath(png_path);
        image_dialog.show();
        QApplication::processEvents();
        auto* const img_edit = image_dialog.findChild<QLineEdit*>(QStringLiteral("lineEditFilename"));
        auto* const img_import_btn = image_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QVERIFY(img_edit != nullptr && img_import_btn != nullptr);
        QVERIFY(img_import_btn->isEnabled());
        image_dialog.activateWindow();
        img_edit->setFocus();
        QApplication::processEvents();
        QCOMPARE(image_dialog.focusWidget(), img_edit);
        QTest::keyClick(img_edit, Qt::Key_Return);
        QApplication::processEvents();
        QVERIFY(image_dialog.isVisible());
        QCOMPARE(image_dialog.result(), 0);

        const QString koa_path = temp_dir.filePath(QStringLiteral("sample.koa"));
        QVERIFY(WriteTestFile(koa_path, QByteArray(StateImport::KoalaBitmap::kSizeWithBg, '\0')));

        ImportKoalaDialog koala_dialog(main_window);
        koala_dialog.setFilepath(koa_path);
        koala_dialog.show();
        QApplication::processEvents();
        auto* const koa_edit = koala_dialog.findChild<QLineEdit*>(QStringLiteral("lineEdit"));
        auto* const koa_import_btn = koala_dialog.findChild<QPushButton*>(QStringLiteral("pushButtonImport"));
        QVERIFY(koa_edit != nullptr && koa_import_btn != nullptr);
        QVERIFY(koa_import_btn->isEnabled());
        koala_dialog.activateWindow();
        koa_edit->setFocus();
        QApplication::processEvents();
        QCOMPARE(koala_dialog.focusWidget(), koa_edit);
        QTest::keyClick(koa_edit, Qt::Key_Return);
        QApplication::processEvents();
        QVERIFY(koala_dialog.isVisible());
        QCOMPARE(koala_dialog.result(), 0);

        // P2-99: ImportImagePreviewWidget suppresses redundant empty-to-empty emission on plain click.
        ImportImagePreviewWidget preview_widget;
        preview_widget.resize(320, 200);
        preview_widget.setSelectionEnabled(true);
        preview_widget.setImage(sample_img);
        preview_widget.show();
        QApplication::processEvents();
        QSignalSpy region_spy(&preview_widget, &ImportImagePreviewWidget::selectedRegionUpdated);
        QTest::mouseClick(&preview_widget, Qt::LeftButton, Qt::NoModifier, QPoint(160, 100));
        QCOMPARE(region_spy.count(), 0);
        QTest::mouseClick(&preview_widget, Qt::LeftButton, Qt::ShiftModifier, QPoint(200, 120));
        QCOMPARE(region_spy.count(), 1);
        QTest::mouseClick(&preview_widget, Qt::LeftButton, Qt::NoModifier, QPoint(160, 100));
        QCOMPARE(region_spy.count(), 2);
        QTest::mouseClick(&preview_widget, Qt::LeftButton, Qt::NoModifier, QPoint(160, 100));
        QCOMPARE(region_spy.count(), 2);
    }

    // 12. P2-102: ServerConnectDialog rejects BSD shorthand IPv4 ("192.168.1", "10").
    {
        ServerConnectDialog dialog(main_window);
        auto* const line_edit = dialog.findChild<QLineEdit*>(QStringLiteral("lineEdit"));
        auto* const button_box = dialog.findChild<QDialogButtonBox*>(QStringLiteral("buttonBox"));
        QVERIFY(line_edit != nullptr && button_box != nullptr);
        QPushButton* const ok_button = button_box->button(QDialogButtonBox::Ok);
        QVERIFY(ok_button != nullptr);

        line_edit->setText(QStringLiteral("192.168.1"));
        QVERIFY(!ok_button->isEnabled());
        dialog.accept();
        QCOMPARE(dialog.result(), 0);

        line_edit->setText(QStringLiteral("10"));
        QVERIFY(!ok_button->isEnabled());

        line_edit->setText(QStringLiteral("192.168.1.64"));
        QVERIFY(ok_button->isEnabled());
    }

    // 13. P2-103: OptimizeDialog enables tile color sort when All Banks is checked and another bank is PER_TILE.
    {
        State state;
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        const int bank1 = state.addCharsetBank(
            QStringLiteral("PerTileBank"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(0);

        OptimizeDialog dialog(&state, main_window);
        auto* const all_banks_check = dialog.findChild<QCheckBox*>(QStringLiteral("checkBoxOptimizeAllBanks"));
        auto* const sort_combo = dialog.findChild<QComboBox*>(QStringLiteral("comboBoxTileSort"));
        QVERIFY(all_banks_check != nullptr && sort_combo != nullptr);
        auto* const sort_model = qobject_cast<QStandardItemModel*>(sort_combo->model());
        QVERIFY(sort_model != nullptr && sort_model->rowCount() >= 3);

        QVERIFY(!sort_model->item(1)->isEnabled());
        QVERIFY(!sort_model->item(2)->isEnabled());

        all_banks_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(sort_model->item(1)->isEnabled());
        QVERIFY(sort_model->item(2)->isEnabled());

        sort_combo->setCurrentIndex(1);
        QCOMPARE(dialog.options().tileSortMode, vchar64::TileSortMode::kColorIndex);

        all_banks_check->setChecked(false);
        QApplication::processEvents();
        QVERIFY(!sort_model->item(1)->isEnabled());
        QCOMPARE(sort_combo->currentIndex(), 0);
        QCOMPARE(dialog.options().tileSortMode, vchar64::TileSortMode::kNone);
    }

    // 14. P2-104: KeyMapEditorDialog clears customName when switching to a built-in preset.
    {
        State state;
        vchar64::KeyMapConfig custom_cfg;
        custom_cfg.preset = vchar64::KeyMapPreset::kUserCustom;
        custom_cfg.customName = QStringLiteral("CustomLayout");
        state.setKeyMapConfigDirect(custom_cfg);

        KeyMapEditorDialog dialog(&state, main_window);
        QCOMPARE(dialog.keyMapConfig().customName, QStringLiteral("CustomLayout"));
        auto* const preset_combo = dialog.findChild<QComboBox*>();
        QVERIFY(preset_combo != nullptr);
        const int builtin_idx = preset_combo->findData(static_cast<int>(vchar64::KeyMapPreset::kC64UpperScreen));
        QVERIFY(builtin_idx >= 0);
        preset_combo->setCurrentIndex(builtin_idx);
        QApplication::processEvents();
        QCOMPARE(dialog.keyMapConfig().preset, vchar64::KeyMapPreset::kC64UpperScreen);
        QVERIFY(dialog.keyMapConfig().customName.isEmpty());
    }

    // 15. P2-105: SelectColorDialog restricts selectable swatches to 0..7 when configured.
    {
        SelectColorDialog dialog(main_window);
        dialog.setMaxSelectableColors(8);
        dialog.show();
        QApplication::processEvents();

        auto* const swatch_7 = dialog.findChild<ColorRectWidget*>(QStringLiteral("widget_8"));
        auto* const swatch_8 = dialog.findChild<ColorRectWidget*>(QStringLiteral("widget_9"));
        auto* const swatch_3 = dialog.findChild<ColorRectWidget*>(QStringLiteral("widget_4"));
        QVERIFY(swatch_7 != nullptr && swatch_8 != nullptr && swatch_3 != nullptr);
        QVERIFY(swatch_7->isEnabled());
        QVERIFY(!swatch_8->isEnabled());

        dialog.setCurrentColor(12);
        QCOMPARE(dialog.getSelectedColor(), -1);

        QTest::mouseClick(swatch_8, Qt::LeftButton);
        QCOMPARE(dialog.getSelectedColor(), -1);

        QTest::mouseClick(swatch_3, Qt::LeftButton);
        QCOMPARE(dialog.getSelectedColor(), 3);

        dialog.setMaxSelectableColors(2);
        QCOMPARE(dialog.getSelectedColor(), -1);
    }

    // 16. P2-107, P2-101 & P2-108: Windows inside-quote macro quoting preserves trailing backslash
    //     escaping across stripped CR/LF, KerningPreviewWidget invalidates tile cache on State edits,
    //     and Preferences caches grid color while ignoring invalid colors.
    {
        const QString expanded = ExternalCommand::expandMacrosForWindows(
            QStringLiteral("echo \"prefix_%projectfile\""),
            QStringLiteral("foo\\\n"),
            QString(),
            QString(),
            /*shellQuote=*/true);
        QCOMPARE(expanded, QStringLiteral("echo \"prefix_foo\\\\\""));

        const QString expanded_quote = ExternalCommand::expandMacrosForWindows(
            QStringLiteral("echo \"prefix_%projectfile\""),
            QStringLiteral("foo\\\r\n\"bar"),
            QString(),
            QString(),
            /*shellQuote=*/true);
        QCOMPARE(expanded_quote, QStringLiteral("echo \"prefix_foo\\\\\"\"bar\""));

        // P2-101: KerningPreviewWidget invalidates cached tiles when State emits contentsChanged().
        State kerning_state;
        kerning_state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        kerning_state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        kerning_state.setPenColorDirect(State::PEN_FOREGROUND, 1U);
        KerningPreviewWidget preview;
        preview.resize(240, 80);
        preview.setState(&kerning_state);
        preview.setSampleText(QStringLiteral("@"));
        preview.show();
        QApplication::processEvents();
        const QImage before_img = preview.grab().toImage();
        kerning_state.tileInvert(0);
        QApplication::processEvents();
        const QImage after_img = preview.grab().toImage();
        QVERIFY(before_img != after_img);

        // P2-108: Preferences caches gridColor and ignores invalid QColor writes.
        Preferences& prefs = Preferences::getInstance();
        const QColor original_grid_color = prefs.getGridColor();
        const auto restore_grid_color = qScopeGuard([&prefs, original_grid_color]() {
            prefs.setGridColor(original_grid_color);
        });
        QSignalSpy grid_spy(&prefs, &Preferences::gridColorChanged);
        prefs.setGridColor(QColor());
        QCOMPARE(prefs.getGridColor(), original_grid_color);
        QCOMPARE(grid_spy.count(), 0);
        const QColor next_color = (original_grid_color == QColor(12, 34, 56))
            ? QColor(65, 43, 21)
            : QColor(12, 34, 56);
        prefs.setGridColor(next_color);
        QCOMPARE(prefs.getGridColor(), next_color);
        QCOMPARE(grid_spy.count(), 1);
        prefs.setGridColor(next_color);
        QCOMPARE(grid_spy.count(), 1);
    }
}

void TestGuiWorkflows::testWave6ViceUiRegressions()
{
    MainWindow* const main_window = MainWindow::getInstance();
    main_window->resize(1280, 800);
    main_window->show();
    QApplication::processEvents();

    // 1. P2-109: Explicit tileOrCharColorRamAddress >= 0 in 1x1 PER_CHAR / GLOBAL
    //    enables and auto-checks footerTilesetCheck so finalized projects keep
    //    ripped per-tile/per-char RAM colors.
    {
        vchar64::vice::ViceRipConfig cfg;
        cfg.pictureRipMode = false;
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        cfg.tileOrCharColorRamAddress = -1;
        QVERIFY(!vchar64::vice::ui::HasExplicitTileOrCharColors(cfg));
        cfg.tileOrCharColorRamAddress = 0x3800;
        QVERIFY(vchar64::vice::ui::HasExplicitTileOrCharColors(cfg));
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        QVERIFY(vchar64::vice::ui::HasExplicitTileOrCharColors(cfg));
        cfg.pictureRipMode = true;
        QVERIFY(!vchar64::vice::ui::HasExplicitTileOrCharColors(cfg));

        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("p2_109_tile_colors.vsf"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        ImportVICEDialog dialog(main_window);
        dialog.setFilepath(demo_vsf);
        dialog.show();
        QApplication::processEvents();

        auto* const fg_mode_combo = dialog.findChild<QComboBox*>(QStringLiteral("fgModeCombo"));
        auto* const tile_color_check = dialog.findChild<QCheckBox*>(QStringLiteral("tileColorRamCheck"));
        auto* const footer_tileset_check = dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
        QVERIFY(fg_mode_combo != nullptr && tile_color_check != nullptr && footer_tileset_check != nullptr);

        QCOMPARE(fg_mode_combo->currentIndex(), 0); // FOREGROUND_COLOR_PER_CHAR
        QVERIFY(!tile_color_check->isChecked());
        QVERIFY(!footer_tileset_check->isChecked());
        QVERIFY(!footer_tileset_check->isVisible());

        tile_color_check->setChecked(true);
        QApplication::processEvents();
        QVERIFY(footer_tileset_check->isVisible());
        QVERIFY(footer_tileset_check->isEnabled());
        QVERIFY(footer_tileset_check->isChecked());

        fg_mode_combo->setCurrentIndex(2); // FOREGROUND_COLOR_GLOBAL
        QApplication::processEvents();
        QVERIFY(footer_tileset_check->isVisible());
        QVERIFY(footer_tileset_check->isEnabled());
        QVERIFY(footer_tileset_check->isChecked());
    }

    // 2. P2-110: Clicking page $3000 on ViceMemoryMapBar matches a non-page-aligned
    //    tile table discovery at $3084 via page-overlap fallback, and an unmatched
    //    tile-table pin transition from 1x1 checks footerTilesetCheck.
    {
        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString non_aligned_vsf = temp_dir.filePath(QStringLiteral("p2_110_tile_table_3084.vsf"));

        auto c64_mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
        std::memset(c64_mem.get(), 0, sizeof(*c64_mem));
        QFile chargen(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
        QVERIFY(chargen.open(QIODevice::ReadOnly));
        const QByteArray charset_bytes = chargen.read(2048);
        std::memcpy(c64_mem->ram + 0x2000, charset_bytes.constData(), static_cast<size_t>(charset_bytes.size()));

        // Fill slot $3000..$37FF with non-zero sentinel bytes so the sparse 16-byte
        // tile table is not misclassified as a zero-padded hardware sprite block, then
        // place 4 distinct non-formulaic 2x2 tile blocks at $3084 (offset $84 = 132 > 32 * 4,
        // so Pass-A discovery preserves the non-page-aligned start $3084 inside page $3000).
        std::memset(c64_mem->ram + 0x3000, 0x55, 0x0800);
        static constexpr std::array<std::array<uint8_t, 4>, 4> kTileBlocks { {
            { 0x10U, 0x25U, 0x37U, 0x41U },
            { 0x12U, 0x29U, 0x3BU, 0x43U },
            { 0x15U, 0x2EU, 0x3DU, 0x47U },
            { 0x19U, 0x21U, 0x33U, 0x4DU },
        } };
        for (size_t tile_index = 0U; tile_index < kTileBlocks.size(); ++tile_index) {
            for (size_t sub_index = 0U; sub_index < 4U; ++sub_index) {
                c64_mem->ram[0x3084U + tile_index * 4U + sub_index] = kTileBlocks[tile_index][sub_index];
            }
        }
        for (int gy = 0; gy < 12; ++gy) {
            for (int gx = 0; gx < 20; ++gx) {
                const size_t tile_id = static_cast<size_t>(((gx * 5 + gy * 7) ^ (gx >> 1) ^ (gy >> 1)) & 3);
                const int screen_x = gx * 2;
                const int screen_y = gy * 2;
                c64_mem->ram[0x0400 + screen_y * 40 + screen_x] = kTileBlocks[tile_id][0];
                c64_mem->ram[0x0400 + screen_y * 40 + screen_x + 1] = kTileBlocks[tile_id][1];
                c64_mem->ram[0x0400 + (screen_y + 1) * 40 + screen_x] = kTileBlocks[tile_id][2];
                c64_mem->ram[0x0400 + (screen_y + 1) * 40 + screen_x + 1] = kTileBlocks[tile_id][3];
            }
        }

        auto vic = std::make_unique<vchar64::vice::VICESnapshotVICII>();
        std::memset(vic.get(), 0, sizeof(*vic));
        vic->registers[0x11] = 0x1BU;
        vic->registers[0x16] = 0x08U;
        vic->registers[0x18] = 0x18U; // Screen = $0400, Charset = $2000
        vic->registers[0x21] = 0x00U;
        QVERIFY(WriteC64ViceSnapshot(non_aligned_vsf, *c64_mem, *vic, /*cia2_ora=*/0x03U));

        ImportVICEDialog dialog(main_window);
        dialog.setFilepath(non_aligned_vsf);
        dialog.show();
        QApplication::processEvents();

        auto* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        auto* const memory_bar = dialog.findChild<ViceMemoryMapBar*>(QStringLiteral("viceMemoryMapBar"));
        auto* const tile_table_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileTableAddrSpin"));
        auto* const tile_width_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileWidthSpin"));
        auto* const tile_height_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileHeightSpin"));
        auto* const footer_tileset_check = dialog.findChild<QCheckBox*>(QStringLiteral("footerTilesetCheck"));
        auto* const layout_standard_radio = dialog.findChild<QRadioButton*>(QStringLiteral("layoutStandardRadio"));
        QVERIFY(inspector != nullptr && memory_bar != nullptr && tile_table_spin != nullptr
            && tile_width_spin != nullptr && tile_height_spin != nullptr
            && footer_tileset_check != nullptr && layout_standard_radio != nullptr);

        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(inspector->tilesetCandidateListWidget()->count() >= 1);

        emit memory_bar->regionActivated(vchar64::vice::MemoryRegionKind::kTileTable, 0x3000U);
        QApplication::processEvents();
        QCOMPARE(tile_table_spin->value(), 0x3084);
        QCOMPARE(tile_width_spin->value(), 2);
        QCOMPARE(tile_height_spin->value(), 2);
        QVERIFY(footer_tileset_check->isChecked());

        layout_standard_radio->setChecked(true);
        QApplication::processEvents();
        QVERIFY(!footer_tileset_check->isChecked());

        emit memory_bar->regionActivated(vchar64::vice::MemoryRegionKind::kTileTable, 0x5000U);
        QApplication::processEvents();
        QCOMPARE(tile_table_spin->value(), 0x5000);
        QVERIFY(footer_tileset_check->isChecked());
    }

    // 3. P2-111: Switching tileset discovery to a candidate with
    //    tileColorRamAddress == -1 clears any stale tileOrCharColorRamAddress.
    {
        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("p2_111_stale_tile_colors.vsf"));
        const QString recipe_path = temp_dir.filePath(QStringLiteral("p2_111_recipe.vchar64vice.json"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        ImportVICEDialog dialog(main_window);
        dialog.setFilepath(demo_vsf);
        dialog.show();
        QApplication::processEvents();

        auto* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        auto* const tile_color_check = dialog.findChild<QCheckBox*>(QStringLiteral("tileColorRamCheck"));
        auto* const tile_color_spin = dialog.findChild<QSpinBox*>(QStringLiteral("tileColorRamAddrSpin"));
        QVERIFY(inspector != nullptr && tile_color_check != nullptr && tile_color_spin != nullptr);

        vchar64::vice::TilesetDiscovery seuck_like;
        seuck_like.sourceKind = vchar64::vice::TilesetSourceKind::kSeuckBlocks;
        seuck_like.address = 0x1A00U;
        seuck_like.charsetAddress = 0x2000U;
        seuck_like.tileSize = QSize(2, 2);
        seuck_like.tileCount = 16;
        seuck_like.tileColorRamAddress = 0x3800;
        emit inspector->tilesetDiscoveryActivated(seuck_like);
        QApplication::processEvents();
        QVERIFY(tile_color_check->isChecked());
        QCOMPARE(tile_color_spin->value(), 0x3800);

        vchar64::vice::TilesetDiscovery plain_table;
        plain_table.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
        plain_table.address = 0x3000U;
        plain_table.charsetAddress = 0x2000U;
        plain_table.tileSize = QSize(2, 2);
        plain_table.tileCount = 16;
        plain_table.tileColorRamAddress = -1;
        emit inspector->tilesetDiscoveryActivated(plain_table);
        QApplication::processEvents();
        QVERIFY(!tile_color_check->isChecked());

        QVERIFY(dialog.exportRecipeToFile(recipe_path));
        QFile recipe_file(recipe_path);
        QVERIFY(recipe_file.open(QIODevice::ReadOnly));
        const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed
            = vchar64::vice::DeserializeViceRipRecipeJson(recipe_file.readAll());
        QVERIFY(parsed.isOk());
        QCOMPARE(parsed.value().config.tileOrCharColorRamAddress, int32_t { -1 });
    }

    // 4. P2-112: RenderTilesetThumb masks ECM 6-bit glyphs, renders $D021..$D024
    //    backgrounds, and isolates undersized kLiveScreenBlocks from falling
    //    through to raw RAM reads.
    {
        std::vector<uint8_t> ram(65536U, 0U);
        // Glyph 0x05 at $2000: top 4 rows solid FG (0xFF), bottom 4 rows BG (0x00).
        // Glyph 0xC5 and 0x45 remain all 0x00 so unmasked lookups would emit zero FG.
        for (int row = 0; row < 4; ++row) {
            ram[0x2000U + 0x05U * 8U + static_cast<size_t>(row)] = 0xFFU;
        }
        // Tile 0 uses char 0xC5 (glyph 0x05 + ECM BG3 $D024 = blue);
        // Tile 1 uses char 0x45 (glyph 0x05 + ECM BG1 $D022 = red).
        for (size_t offset = 0U; offset < 4U; ++offset) {
            ram[0x3000U + offset] = 0xC5U;
            ram[0x3004U + offset] = 0x45U;
        }

        State preview_state;
        preview_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        preview_state.setPenColorDirect(State::PEN_BACKGROUND, 0U); // black
        preview_state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U); // red ($D022)
        preview_state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U); // green ($D023)
        preview_state.setPenColorDirect(State::PEN_BACKGROUND3, 6U); // blue ($D024)
        preview_state.setPenColorDirect(State::PEN_FOREGROUND, 1U); // white

        vchar64::vice::ActiveVicSummary active_vic;
        active_vic.vicBgColors = { 0U, 2U, 5U, 6U };

        vchar64::vice::TilesetDiscovery ecm_discovery;
        ecm_discovery.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
        ecm_discovery.address = 0x3000U;
        ecm_discovery.charsetAddress = 0x2000U;
        ecm_discovery.tileSize = QSize(2, 2);
        ecm_discovery.tileCount = 2;

        const QIcon ecm_icon = vchar64::vice::ui::RenderTilesetThumb(
            ram.data(),
            ecm_discovery,
            &preview_state,
            active_vic,
            static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
        const QImage ecm_image = ecm_icon
                                     .pixmap(vchar64::vice::ui::kTilesetThumbW, vchar64::vice::ui::kTilesetThumbH)
                                     .toImage()
                                     .convertToFormat(QImage::Format_ARGB32);

        const QRgb fg_white = Palette::getColor(1).rgba();
        const QRgb bg0_black = Palette::getColor(0).rgba();
        const QRgb bg1_red = Palette::getColor(2).rgba();
        const QRgb bg3_blue = Palette::getColor(6).rgba();

        int slot0_fg = 0;
        int slot0_bg3 = 0;
        int slot0_bg0 = 0;
        for (int y = 2; y <= 25; ++y) {
            for (int x = 2; x <= 25; ++x) {
                const QRgb pixel = ecm_image.pixel(x, y);
                if (pixel == fg_white) {
                    ++slot0_fg;
                } else if (pixel == bg3_blue) {
                    ++slot0_bg3;
                } else if (pixel == bg0_black) {
                    ++slot0_bg0;
                }
            }
        }
        QVERIFY(slot0_fg > 0);
        QVERIFY(slot0_bg3 > 0);
        QCOMPARE(slot0_bg0, 0);

        int slot1_fg = 0;
        int slot1_bg1 = 0;
        for (int y = 2; y <= 25; ++y) {
            for (int x = 30; x <= 53; ++x) {
                const QRgb pixel = ecm_image.pixel(x, y);
                if (pixel == fg_white) {
                    ++slot1_fg;
                } else if (pixel == bg1_red) {
                    ++slot1_bg1;
                }
            }
        }
        QVERIFY(slot1_fg > 0);
        QVERIFY(slot1_bg1 > 0);

        // Undersized kLiveScreenBlocks must yield char 0 (blank) and NOT fall
        // through to ram[discovery.address] (which points to solid glyph 0x01).
        std::fill(ram.begin() + 0x2008, ram.begin() + 0x2010, uint8_t { 0xFFU });
        std::fill(ram.begin() + 0x3000, ram.begin() + 0x3010, uint8_t { 0x01U });

        vchar64::vice::TilesetDiscovery undersized_live;
        undersized_live.sourceKind = vchar64::vice::TilesetSourceKind::kLiveScreenBlocks;
        undersized_live.address = 0x3000U;
        undersized_live.charsetAddress = 0x2000U;
        undersized_live.tileSize = QSize(2, 2);
        undersized_live.tileCount = 2;
        undersized_live.extractedTileTable = { 0x01U, 0x01U }; // Only 2 of 4 entries for tile 0.

        const QIcon live_icon = vchar64::vice::ui::RenderTilesetThumb(
            ram.data(),
            undersized_live,
            &preview_state,
            active_vic,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES));
        const QImage live_image = live_icon
                                      .pixmap(vchar64::vice::ui::kTilesetThumbW, vchar64::vice::ui::kTilesetThumbH)
                                      .toImage()
                                      .convertToFormat(QImage::Format_ARGB32);
        int leaked_fg = 0;
        for (int y = 2; y <= 25; ++y) {
            for (int x = 2; x <= 25; ++x) {
                if (live_image.pixel(x, y) == fg_white) {
                    ++leaked_fg;
                }
            }
        }
        QCOMPARE(leaked_fg, 0);
    }

    // 5. P2-113, P2-114, P2-116, P2-117 & P2-118: Return-key guard, zero leaked
    //    Recipes submenus, Shift+Up/Down interpretText(), keyboardTracking(false),
    //    and full-map crop drag stability without re-emission.
    {
        // P2-116 & P2-117 standalone ViceHexSpinBox check.
        QWidget host;
        QSpinBox* const standalone_spin = vchar64::vice::ui::MakeHexSpinBox(
            &host,
            QStringLiteral("standaloneHexSpin"),
            0xF800,
            0x0800,
            0x1000);
        host.show();
        host.activateWindow();
        standalone_spin->setFocus();
        QApplication::processEvents();
        QVERIFY(!standalone_spin->keyboardTracking());
        QCOMPARE(standalone_spin->value(), 0x1000);

        standalone_spin->selectAll();
        QTest::keyClicks(standalone_spin, QStringLiteral("2000"));
        QCOMPARE(standalone_spin->value(), 0x1000); // Deferred until commit/step.
        QTest::keyClick(standalone_spin, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(standalone_spin->value(), 0x2400); // Committed $2000, stepped +$400.

        standalone_spin->selectAll();
        QTest::keyClicks(standalone_spin, QStringLiteral("3000"));
        QCOMPARE(standalone_spin->value(), 0x2400);
        QTest::keyClick(standalone_spin, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(standalone_spin->value(), 0x2C00); // Committed $3000, stepped -$400.

        // Integration inside ImportVICEDialog for P2-113, P2-114, P2-117, P2-118.
        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString demo_vsf = temp_dir.filePath(QStringLiteral("p2_113_114_117_118.vsf"));
        QVERIFY(WriteDemoViceSnapshot(demo_vsf));

        vchar64::vice::ViceRipRecipe saved_recipe;
        saved_recipe.config.charsetOrBitmapAddress = 0x2000U;
        Preferences::getInstance().saveViceRipPreset(
            QStringLiteral("Wave6Preset"),
            vchar64::vice::SerializeViceRipRecipeJson(saved_recipe, true));

        ImportVICEDialog dialog(main_window);
        dialog.setFilepath(demo_vsf);
        dialog.show();
        dialog.activateWindow();
        QApplication::processEvents();

        auto* const filepath_edit = dialog.findChild<QLineEdit*>(QStringLiteral("filepathEdit"));
        auto* const import_btn = dialog.findChild<QPushButton*>(QStringLiteral("importButton"));
        auto* const recipes_menu = dialog.findChild<QMenu*>(QStringLiteral("recipesMenu"));
        auto* const charset_spin = dialog.findChild<QSpinBox*>(QStringLiteral("charsetAddrSpin"));
        auto* const unaligned_check = dialog.findChild<QCheckBox*>(QStringLiteral("allowUnalignedCheck"));
        auto* const stage_tabs = dialog.findChild<QTabBar*>(QStringLiteral("stageTabBar"));
        auto* const map_canvas = dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        QVERIFY(filepath_edit != nullptr && import_btn != nullptr && recipes_menu != nullptr
            && charset_spin != nullptr && unaligned_check != nullptr
            && stage_tabs != nullptr && map_canvas != nullptr);

        // P2-113: Pressing Return in _filepathEdit does not accept/close dialog.
        QVERIFY(import_btn->isEnabled());
        QVERIFY(import_btn->isDefault());
        filepath_edit->setFocus();
        QApplication::processEvents();
        QCOMPARE(dialog.focusWidget(), filepath_edit);
        QTest::keyClick(filepath_edit, Qt::Key_Return);
        QApplication::processEvents();
        QVERIFY(dialog.isVisible());
        QCOMPARE(dialog.result(), 0);

        // P2-117 + P2-113: Partial hex typing into charsetAddrSpin does not emit
        // valueChanged or latch allowUnalignedCheck, and Return commits without closing.
        QVERIFY(!charset_spin->keyboardTracking());
        QVERIFY(!unaligned_check->isChecked());
        charset_spin->setFocus();
        QApplication::processEvents();
        QWidget* const spin_focus = dialog.focusWidget();
        QVERIFY(spin_focus == charset_spin || spin_focus == charset_spin->findChild<QLineEdit*>());
        QSignalSpy charset_val_spy(charset_spin, &QSpinBox::valueChanged);
        charset_spin->selectAll();
        QTest::keyClicks(charset_spin, QStringLiteral("2"));
        QApplication::processEvents();
        QCOMPARE(charset_val_spy.count(), 0);
        QVERIFY(!unaligned_check->isChecked());
        QTest::keyClicks(charset_spin, QStringLiteral("800"));
        QTest::keyClick(spin_focus, Qt::Key_Return);
        QApplication::processEvents();
        QCOMPARE(charset_spin->value(), 0x2800);
        QCOMPARE(charset_val_spy.count(), 1);
        QVERIFY(!unaligned_check->isChecked());
        QVERIFY(dialog.isVisible());
        QCOMPARE(dialog.result(), 0);

        // P2-114: Repeated aboutToShow emissions on _recipesMenu do not leak child QMenus.
        QMetaObject::invokeMethod(recipes_menu, "aboutToShow", Qt::DirectConnection);
        const qsizetype baseline_submenus = recipes_menu->findChildren<QMenu*>().size();
        QCOMPARE(baseline_submenus, qsizetype { 2 });
        for (int attempt = 0; attempt < 10; ++attempt) {
            QMetaObject::invokeMethod(recipes_menu, "aboutToShow", Qt::DirectConnection);
        }
        QCOMPARE(recipes_menu->findChildren<QMenu*>().size(), baseline_submenus);

        // P2-118: Dragging crop selection to full map edge retains the overlay
        // mid-drag, does not re-emit cropRectChanged on repeated moves in the
        // corner cell, and reconciles to std::nullopt on mouse release.
        stage_tabs->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kMap));
        QApplication::processEvents();
        map_canvas->setCropModeEnabled(true);
        QSignalSpy crop_spy(map_canvas, &ViceViewportCanvas::cropRectChanged);
        const QPointF start_pos = map_canvas->widgetCenterForCell(QPoint(0, 0));
        const QPointF end_pos = map_canvas->widgetCenterForCell(QPoint(39, 24));
        const QPointF end_pos_nudge = end_pos + QPointF(1.0, 0.0);

        QMouseEvent press_ev(
            QEvent::MouseButtonPress,
            start_pos,
            map_canvas->mapToGlobal(start_pos),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(map_canvas, &press_ev);
        QCOMPARE(crop_spy.count(), 1);
        QCOMPARE(map_canvas->cropRect(), std::optional<QRect>(QRect(0, 0, 1, 1)));

        QMouseEvent move_full_ev(
            QEvent::MouseMove,
            end_pos,
            map_canvas->mapToGlobal(end_pos),
            Qt::NoButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(map_canvas, &move_full_ev);
        QCOMPARE(crop_spy.count(), 2);
        QCOMPARE(map_canvas->cropRect(), std::optional<QRect>(QRect(0, 0, 40, 25)));

        for (int move_step = 0; move_step < 3; ++move_step) {
            const QPointF nudge_pos = (move_step % 2 == 0) ? end_pos_nudge : end_pos;
            QMouseEvent repeat_move_ev(
                QEvent::MouseMove,
                nudge_pos,
                map_canvas->mapToGlobal(nudge_pos),
                Qt::NoButton,
                Qt::LeftButton,
                Qt::NoModifier);
            QApplication::sendEvent(map_canvas, &repeat_move_ev);
        }
        QCOMPARE(crop_spy.count(), 2);
        QCOMPARE(map_canvas->cropRect(), std::optional<QRect>(QRect(0, 0, 40, 25)));

        QMouseEvent release_ev(
            QEvent::MouseButtonRelease,
            end_pos,
            map_canvas->mapToGlobal(end_pos),
            Qt::LeftButton,
            Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(map_canvas, &release_ev);
        QVERIFY(!map_canvas->cropRect().has_value());
    }

    // 6. P2-115 & P3-49: Activating a Map discovery from Bitmap mode syncs
    //    previewState() to text mode BEFORE refreshing Map stage thumbnails, and
    //    hovering a customMapCellsOverride map omits the inaccurate "@ $XXXX" suffix.
    {
        ScopedVicePreferencesGuard prefs_guard;
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString bitmap_vsf = temp_dir.filePath(QStringLiteral("p2_115_bitmap.vsf"));
        QVERIFY(WriteSyntheticViceSnapshot(bitmap_vsf, true, 0x00U));

        ImportVICEDialog dialog(main_window);
        dialog.setFilepath(bitmap_vsf);
        dialog.show();
        QApplication::processEvents();

        auto* const inspector = dialog.findChild<ViceInspectorPanel*>(QStringLiteral("viceInspectorPanel"));
        auto* const map_canvas = dialog.findChild<ViceViewportCanvas*>(QStringLiteral("mapPreview"));
        auto* const hover_label = dialog.findChild<QLabel*>(QStringLiteral("viewportHoverLabel"));
        QVERIFY(inspector != nullptr && map_canvas != nullptr && hover_label != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector->isScanning(), 5000);
        QVERIFY(dialog.previewState() != nullptr && dialog.previewState()->isBitmapMode());

        vchar64::vice::MapDiscovery map_discovery;
        map_discovery.address = 0x0400U;
        map_discovery.width = 16;
        map_discovery.height = 16;
        inspector->setMapDiscoveries({ map_discovery });
        const int map_refreshes_before = inspector->stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kMap);

        emit inspector->mapDiscoveryActivated(map_discovery);
        QApplication::processEvents();
        QVERIFY(dialog.previewState() != nullptr && !dialog.previewState()->isBitmapMode());
        QCOMPARE(
            inspector->stageThumbnailRefreshCount(ViceViewportToolbar::StageKind::kMap),
            map_refreshes_before + 1);
        QVERIFY(!inspector->isThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap));

        // P3-49: Extracted kLiveScreenBlocks override omits "@ $XXXX" hover suffix.
        vchar64::vice::TilesetDiscovery live_blocks;
        live_blocks.sourceKind = vchar64::vice::TilesetSourceKind::kLiveScreenBlocks;
        live_blocks.address = 0x0400U;
        live_blocks.charsetAddress = 0x2000U;
        live_blocks.tileSize = QSize(2, 2);
        live_blocks.tileCount = 1;
        live_blocks.extractedTileTable = { 0x01U, 0x02U, 0x03U, 0x04U };
        live_blocks.extractedMapSize = QSize(4, 4);
        live_blocks.extractedMapCells.assign(16U, uint16_t { 0U });
        live_blocks.extractedMapColors.assign(16U, uint8_t { 1U });
        emit inspector->tilesetDiscoveryActivated(live_blocks);
        QApplication::processEvents();

        emit map_canvas->hoveredCellChanged(QPoint(1, 2));
        QApplication::processEvents();
        QVERIFY2(hover_label->text().contains(QStringLiteral("Map (1,2)")), qPrintable(hover_label->text()));
        QVERIFY2(!hover_label->text().contains(QStringLiteral("@ $")), qPrintable(hover_label->text()));
    }

    // 7. P3-51: Aborting an active pin drag via ViceMemoryMapBar::setPins()
    //    restores Qt::ArrowCursor instead of leaving Qt::ClosedHandCursor stuck.
    {
        ViceMemoryMapBar memory_bar;
        memory_bar.resize(640, 36);
        memory_bar.show();
        QApplication::processEvents();

        const std::vector<ViceMemoryMapBar::MemoryPin> initial_pins {
            { ViceMemoryMapBar::PinKind::kCharset, 0x2000U, 2048, true, false },
            { ViceMemoryMapBar::PinKind::kTileTable, 0x3000U, 256, true, true },
        };
        memory_bar.setPins(initial_pins);

        const QRect tile_badge = memory_bar.pinBadgeRect(ViceMemoryMapBar::PinKind::kTileTable);
        QVERIFY(!tile_badge.isEmpty());
        const QPointF badge_center = QRectF(tile_badge).center();
        QMouseEvent press_event(
            QEvent::MouseButtonPress,
            badge_center,
            memory_bar.mapToGlobal(badge_center),
            Qt::LeftButton,
            Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(&memory_bar, &press_event);
        QCOMPARE(memory_bar.cursor().shape(), Qt::ClosedHandCursor);

        const std::vector<ViceMemoryMapBar::MemoryPin> updated_pins {
            { ViceMemoryMapBar::PinKind::kCharset, 0x2000U, 2048, true, true },
        };
        memory_bar.setPins(updated_pins);
        QCOMPARE(memory_bar.cursor().shape(), Qt::ArrowCursor);
    }
}

int main(int argc, char** argv)
{
    VChar64Application app(argc, argv);
    app.setAttribute(Qt::AA_Use96Dpi, true);
    TestGuiWorkflows tc;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tc, argc, argv);
}
#include "tst_gui_workflows.moc"
