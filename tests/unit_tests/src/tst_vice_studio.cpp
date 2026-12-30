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

// Headless QTest suite for the vchar64_vice library (QTEST_GUILESS_MAIN,
// linking ONLY vchar64_vice + Qt6::Test with zero Qt6::Widgets or Qt6::Network).
//
// Covers all 10 golden C64/C128 .vsf fixtures, synthetic SEUCK fixtures,
// C128 2-bank (128 KiB) & 4-bank (256 KiB) parsing, ViceSnapshot::fromRawMemory(), adversarial binary .vsf
// hardening, modular ripping modes, versioned v1/v2 ViceRipRecipe JSON codecs,
// cancelable map candidate scanning, and atomic undoable incremental merging
// including cropped entity coordinate preservation.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QImage>
#include <QJsonObject>
#include <QLatin1Char>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QUndoStack>
#include <QtEndian>
#include <QtTest>

#include "core/documentimagerenderer.h"
#include "core/result.h"
#include "core/tileatlascache.h"
#include "state.h"
#include "stateexport.h"
#include "test_helpers.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice/vicetilesetscanner.h"

namespace {

using ::vchar64::test::SourcePath;

// Random-access QIODevice backed by a QByteArray that counts exact bytes read so
// zero-length module loop guards remain deterministic regardless of CI jitter.
class CountingBufferDevice final : public QIODevice {
public:
    explicit CountingBufferDevice(const QByteArray& data)
        : data_(data)
    {
    }

    bool isSequential() const override { return false; }
    qint64 size() const override { return data_.size(); }
    [[nodiscard]] qint64 bytes_read() const noexcept { return bytes_read_; }

protected:
    qint64 readData(char* destination, qint64 max_length) override
    {
        const qint64 current_position = pos();
        if (current_position >= data_.size() || max_length <= 0) {
            return 0;
        }
        const qint64 bytes_to_read = std::min(data_.size() - current_position, max_length);
        std::memcpy(destination, data_.constData() + current_position, static_cast<size_t>(bytes_to_read));
        bytes_read_ += bytes_to_read;
        return bytes_to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray data_;
    qint64 bytes_read_ = 0;
};

// Returns a valid 37-byte VICE snapshot header prefix for `machine`.
[[nodiscard]] QByteArray MakeViceHeaderPrefix(const char* machine)
{
    vchar64::vice::VICESnapshotHeader header { };
    std::memcpy(header.id, "VICE Snapshot File\032", sizeof(header.id));
    header.major = 1U;
    header.minor = 1U;
    std::strncpy(header.machine, machine, sizeof(header.machine) - 1U);
    return QByteArray(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
}

// Appends a 22-byte VICE module header and `payload` onto `destination`,
// optionally overriding the encoded module length with `length_override`.
void AppendViceModule(
    QByteArray& destination,
    const char* name,
    const QByteArray& payload,
    uint32_t length_override = 0U)
{
    vchar64::vice::VICESnapshotModule module_header { };
    std::strncpy(module_header.moduleName, name, sizeof(module_header.moduleName) - 1U);
    const uint32_t total_length = (length_override > 0U)
        ? length_override
        : static_cast<uint32_t>(sizeof(module_header) + static_cast<size_t>(payload.size()));
    module_header.length = qToLittleEndian<quint32>(total_length);
    destination.append(reinterpret_cast<const char*>(&module_header), static_cast<qsizetype>(sizeof(module_header)));
    destination.append(payload);
}

// Returns standard C64 Hi-Res text-mode VIC-II registers (`$D011=$1B`,
// `$D016=$08`, `$D018=d018`).
[[nodiscard]] std::array<uint8_t, 64> MakeStandardTextVicRegisters(uint8_t d018 = 0x18U) noexcept
{
    std::array<uint8_t, 64> vic_registers { };
    vic_registers[0x11] = 0x1BU;
    vic_registers[0x16] = 0x08U;
    vic_registers[0x18] = d018;
    return vic_registers;
}

// Builds a synthetic C64 SEUCK snapshot with the `$3FDC` signature, `$F800`
// multicolor charset, `$1A00` 128x 5x5 interleaved blocks, `$B749` per-tile
// colors, `$0900` 8x544 Flip-Y background map, `$EC00` live screen matching
// RAM rows 0..4 (flipped), and a 6502 VIC setup cluster at `$61A2`.
[[nodiscard]] vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> MakeSyntheticSeuckSnapshot()
{
    std::array<uint8_t, 65536> ram { };
    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x0AU);

    static constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";
    std::memcpy(&ram[0x3FDC], kSeuckSignature, sizeof(kSeuckSignature) - 1U);

    // Populate a non-trivial 256-char multicolor charset at $F800..$FFFF.
    for (int char_index = 0; char_index < 256; ++char_index) {
        for (int row = 0; row < 8; ++row) {
            ram[static_cast<size_t>(0xF800 + char_index * 8 + row)]
                = static_cast<uint8_t>(((char_index * 13 + row * 29) & 0xFE) | 0x01);
        }
    }

    // Populate 128 distinct 5x5 interleaved blocks at $1A00..$267F and colors at $B749..$B7C8.
    constexpr int kTileCount = 128;
    constexpr int kTileArea = 25;
    for (int tile_id = 0; tile_id < kTileCount; ++tile_id) {
        ram[static_cast<size_t>(0xB749 + tile_id)] = static_cast<uint8_t>(
            (tile_id == 1) ? 0x0AU : (0x08U + static_cast<unsigned int>(tile_id % 8)));
        for (int cell = 0; cell < kTileArea; ++cell) {
            const uint8_t char_code = static_cast<uint8_t>((tile_id * 2 + cell * 7 + (cell == 0 ? 1 : 0)) & 0xFF);
            ram[static_cast<size_t>(0x1A00 + tile_id * kTileArea + cell)] = char_code;
        }
    }

    // Populate 8x544 Flip-Y background map at $0900..$19FF with varied tile IDs in 0..127.
    constexpr int kMapWidth = 8;
    constexpr int kMapHeight = 544;
    for (int ram_row = 0; ram_row < kMapHeight; ++ram_row) {
        for (int col = 0; col < kMapWidth; ++col) {
            const uint8_t tile_id = static_cast<uint8_t>(((ram_row * 7 + col * 11 + (ram_row / 5) * 3) % 127) + 1);
            ram[static_cast<size_t>(0x0900 + ram_row * kMapWidth + col)] = tile_id;
        }
    }

    // Render RAM rows 0..4 onto live screen $EC00..$EFE7 in Flip-Y order (visual row 0 = RAM row 4).
    for (int screen_tile_y = 0; screen_tile_y < 5; ++screen_tile_y) {
        const int ram_row = 4 - screen_tile_y;
        for (int screen_tile_x = 0; screen_tile_x < kMapWidth; ++screen_tile_x) {
            const uint8_t tile_id = ram[static_cast<size_t>(0x0900 + ram_row * kMapWidth + screen_tile_x)];
            const uint8_t tile_color = ram[static_cast<size_t>(0xB749 + tile_id)] & 0x0FU;
            for (int sub_y = 0; sub_y < 5; ++sub_y) {
                for (int sub_x = 0; sub_x < 5; ++sub_x) {
                    const int cell = sub_y * 5 + sub_x;
                    const uint8_t char_code = ram[static_cast<size_t>(0x1A00 + tile_id * kTileArea + cell)];
                    const int screen_index = (screen_tile_y * 5 + sub_y) * 40 + (screen_tile_x * 5 + sub_x);
                    ram[static_cast<size_t>(0xEC00 + screen_index)] = char_code;
                    color_ram[static_cast<size_t>(screen_index)] = tile_color;
                }
            }
        }
    }

    // Add 6502 VIC register setup cluster with first STA at $61A2:
    // $61A0: LDA #$BC; $61A2: STA $D018; $61A5: LDA #$06; $61A7: STA $D021.
    constexpr std::array<uint8_t, 10> kVicClusterCode {
        0xA9U, 0xBCU, 0x8DU, 0x18U, 0xD0U,
        0xA9U, 0x06U, 0x8DU, 0x21U, 0xD0U
    };
    std::memcpy(&ram[0x61A0], kVicClusterCode.data(), kVicClusterCode.size());

    std::array<uint8_t, 64> vic_registers { };
    vic_registers[0x11] = 0x1BU;
    vic_registers[0x16] = 0x18U; // Multicolor
    vic_registers[0x18] = 0xBCU; // Bank 3: screen $EC00, charset $F800
    vic_registers[0x21] = 0x06U;
    vic_registers[0x22] = 0x0BU;
    vic_registers[0x23] = 0x0FU;

    return vchar64::vice::ViceSnapshot::fromRawMemory(
        { ram },
        color_ram,
        vic_registers,
        /*cia2Ora=*/0x00U,
        /*isC128=*/false,
        QStringLiteral("SynthSeuckGame"));
}

} // namespace

class TestViceStudio : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    // Migrated from tst_stateimport.cpp (6 slots + hidden 7th section)
    void testGoldenViceSnapshotC64AndC128Corpus();
    void testViceSnapshotEcmD011D016D024Extraction();
    void testViceSnapshotZeroModuleLengthInfiniteLoopRegression();
    void testViceSnapshotTruncatedSecondModuleRejected();
    void testViceSnapshotBoundaryAndErrorCases();
    void testViceSnapshotBitmapD018AddressingAndInfoAtomicity();
    void testViceRipOnePerTileGuessedColors();

    // Migrated from tst_animations_profiles_and_keymaps.cpp
    void testViceSnapshotRipperModes();
    void testViceMergeCompatibilityMatrix();
    void testApplyViceMergeToStateEndToEndAndUndoRedo();
    void testViceRamboFullAssetRipAndMapScanner();
    void testViceExtendedTileMapColorsAndMaterialsRip();
    void testViceMergeTilesetMaterialsAndMapSingleUndo();

    // New Milestone 1 vchar64_vice foundation tests
    void testViceSnapshotC128MultiBankAndFromRawMemory();
    void testViceMapScanCancel();
    void testViceRipRecipeV1V2SerializationAndAdversarialJson();

    // New Milestone 2 Smart RAM Analyzer & Incremental Engine tests
    void testViceMemoryAnalyzerSevenSnapshotAccuracyMatrix();
    void testViceMemoryAnalyzerAdversarialAndCancellation();
    void testViceRipSessionDirtyStagesCacheIsolationAndOracle();
    void testViceRipSessionMapCropFinalization();

    // New Milestone 5 Starter Recipe verification
    void testStarterRecipeRamboGameplay();

    // Round 1 Refactor regression tests (Findings 1 & 2)
    void testLiveScreenRamIgnoresCustomMapLayoutAnd16Bit();
    void testBuildFinalizedNewProjectStateHonorsImportTilesetFalse();
    void testBuildFinalizedNewProjectStateBitmapWithoutMapPreservesIdentityMap();

    // Phase 6 Ponytail Audit regression tests (Findings #1, #7, #11)
    void testPonytailAuditRegressions();

    // Heuristics Engine v2: Tilesets, Bitmaps, Visual-Seam Layouts & Scene Bundles
    void testViceHeuristicsV2TilesetsBitmapsAndScenes();
    void testFormulaicRipRecipeSessionAndMerge();
    void testFormulaicAndSeuckHeuristics();
    void testScreenAnchoredMapDiscoveryRealSnapshots();
    void testScreenAnchoredMapDiscoveryColumnMajorAnd16BitLE();
    void testScreenAnchoredMapDiscoveryEcmAnimatedAndAliasControls();
    void testScreenAnchoredMapDiscoveryBoundsAndCancellation();
    void testEcmFinalizeMapCellClampAndApplyTilesetDiscovery();

    // Wave 1 audit regressions (CL-01, B-20)
    void testViceMergeTileColorsNoShrinkAndUnbundledExportSafety();
    void testLiveScreenTilesetScannerNearTopOfRamNoClampUb();

    // Wave 2 audit regressions (B-21, B-22, CL-05)
    void testViceMergeValidateTilePropertiesAndTableBoundsNoEmptyMacro();
    void testViceRipMapBuffers40x25GuardAndDormantSceneSizing();
    void testViceMergeEcmModeBlockingAndHardwarePlatformWarning();

    // Wave 3 audit regressions (Downgrade #3: RenderViceMapCandidateThumbnail clamp UB)
    void testRenderViceMapCandidateThumbnailSmallMaxDimensionsAndExtremeAspects();
    void testPonytailAuditRecipeAndRipperMapCellCap();

    // Multi-charset VICE import (Bank-aware Merge + Opt-in Extra Charsets)
    void testViceRipSessionMultiCharsetNewProjectAndMergePayload();
    void testApplyViceMergeToStateMultiCharsetBanksAndUndoRedo();
    void testWave2ViceMergeBankBindingBeforeMapReplaceAndNewTab();
    void testWave3VicClusterPassBScanSessionClearAndCapacity();
    void testPonytailAuditWave5ViceRegressions();
    void testPonytailAudit1x1PerTileColorsAndVic2ScModule();
    void testViceMergeCrossModeAddNewBankAndNewMapTab();
    void testWave3BViceMergeAndSessionRegressions();
    void testWave3BViceAnalyzerAndScannerRegressions();
};

void TestViceStudio::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    QVERIFY(QDir(QStringLiteral(SOURCE_DIR)).exists());
}

void TestViceStudio::testGoldenViceSnapshotC64AndC128Corpus()
{
    static constexpr std::array<const char*, 10> kSnapshotRelativePaths = {
        "tests/bluemax.vsf",
        "tests/boulder_dash-cave1.vsf",
        "tests/boulder_dash-title.vsf",
        "tests/rambo-bitmap.vsf",
        "tests/rambo-game.vsf",
        "tests/rambo-hiscores.vsf",
        "tests/super-mario-vice3.6.vsf",
        "tests/world_cup_carnival.vsf",
        "tests/the_race_128_vice3.vsf",
        "tests/zorro_screen1.vsf",
    };

    for (const char* relative_path_cstr : kSnapshotRelativePaths) {
        const QString relative_path = QString::fromLatin1(relative_path_cstr);
        const QString full_path = SourcePath(relative_path);
        QVERIFY2(QFileInfo::exists(full_path), qPrintable(full_path));

        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snapshot_result
            = vchar64::vice::ViceSnapshot::loadFromFile(full_path);
        QVERIFY2(
            snapshot_result.isOk(),
            qPrintable(QStringLiteral("%1: %2").arg(relative_path, snapshot_result.isOk() ? QString() : snapshot_result.errorMessage())));

        const vchar64::vice::ViceSnapshot& snapshot = *snapshot_result.value();
        const vchar64::vice::ViceSnapshotInfo& info = snapshot.info();
        const uint8_t* const bank0 = snapshot.ramBankData(0);
        const bool has_non_zero_ram = std::any_of(
            bank0,
            bank0 + vchar64::vice::kViceRamBankBytes,
            [](uint8_t byte) { return byte != 0U; });
        QVERIFY(has_non_zero_ram);
        QVERIFY(snapshot.isRamBankNonEmpty(0));
        QVERIFY(snapshot.bytesRead() > 0);
        QCOMPARE(info.detectedCharsetAddress % 2048U, 0U);
        QCOMPARE(info.detectedScreenRamAddress % 1024U, 0U);
        for (const uint8_t nibble : snapshot.colorRam()) {
            QVERIFY(nibble <= 0x0FU);
        }

        const bool expected_bitmap = relative_path.endsWith(QStringLiteral("rambo-bitmap.vsf"))
            || relative_path.endsWith(QStringLiteral("zorro_screen1.vsf"));
        const bool expected_c128 = relative_path.endsWith(QStringLiteral("the_race_128_vice3.vsf"));
        QVERIFY(info.vicBank <= 3U);
        QCOMPARE(info.detectedBitmapMode, expected_bitmap);
        QCOMPARE(info.isSeuck, false);
        QCOMPARE(info.isC128, expected_c128);
        QCOMPARE(snapshot.isLiveCapture(), false);
        QCOMPARE(snapshot.sourceLabel(), full_path);

        if (relative_path.endsWith(QStringLiteral("rambo-bitmap.vsf"))) {
            QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
            QCOMPARE(info.detectedBitmapAddress, static_cast<uint16_t>(0x4000U));
            QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x6000U));
        } else if (relative_path.endsWith(QStringLiteral("rambo-game.vsf"))) {
            QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x7800U));
            QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x4000U));
            QCOMPARE(static_cast<uint8_t>(snapshot.rawVicRegisters()[0x21] & 0x0FU), static_cast<uint8_t>(11U));
            QCOMPARE(static_cast<uint8_t>(snapshot.rawVicRegisters()[0x22] & 0x0FU), static_cast<uint8_t>(0U));
            QCOMPARE(static_cast<uint8_t>(snapshot.rawVicRegisters()[0x23] & 0x0FU), static_cast<uint8_t>(8U));
        }
    }

    // Verify synthetic SEUCK telemetry decoding (isSeuck, $F800 charset, $EC00 screen).
    {
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> seuck_result
            = MakeSyntheticSeuckSnapshot();
        QVERIFY2(seuck_result.isOk(), qPrintable(seuck_result.isOk() ? QString() : seuck_result.errorMessage()));
        const vchar64::vice::ViceSnapshotInfo& seuck_info = seuck_result.value()->info();
        QCOMPARE(seuck_info.isSeuck, true);
        QCOMPARE(seuck_info.detectedCharsetAddress, static_cast<uint16_t>(0xF800U));
        QCOMPARE(seuck_info.detectedScreenRamAddress, static_cast<uint16_t>(0xEC00U));
    }
}

void TestViceStudio::testViceSnapshotEcmD011D016D024Extraction()
{
    // Migrated from tst_stateimport.cpp:1564-1619 (section 4 of testVChar64V4EcmImportAndValidation).
    QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");

    auto c64mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64mem.get(), 0, sizeof(*c64mem));
    AppendViceModule(
        snapshot_bytes,
        "C64MEM",
        QByteArray(reinterpret_cast<const char*>(c64mem.get()), static_cast<qsizetype>(sizeof(*c64mem))));

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U;
    AppendViceModule(
        snapshot_bytes,
        "CIA2",
        QByteArray(reinterpret_cast<const char*>(&cia2), static_cast<qsizetype>(sizeof(cia2))));

    vchar64::vice::VICESnapshotVICII vic2 { };
    vic2.registers[0x11] = 0x5BU;
    vic2.registers[0x16] = 0x08U;
    vic2.registers[0x18] = 0x14U;
    vic2.registers[0x24] = 0x0AU;
    AppendViceModule(
        snapshot_bytes,
        "VIC-II",
        QByteArray(reinterpret_cast<const char*>(&vic2), static_cast<qsizetype>(sizeof(vic2))));

    QBuffer buffer(&snapshot_bytes);
    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
        = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
    QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
    const std::array<uint8_t, 64>& vic_regs = loaded.value()->rawVicRegisters();
    QCOMPARE(vic_regs[0x11], static_cast<uint8_t>(0x5BU));
    QCOMPARE(vic_regs[0x16], static_cast<uint8_t>(0x08U));
    QCOMPARE(vic_regs[0x24], static_cast<uint8_t>(0x0AU));
    QCOMPARE(loaded.value()->info().detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
}

void TestViceStudio::testViceSnapshotZeroModuleLengthInfiniteLoopRegression()
{
    auto build_snapshot_prefix = []() {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        vchar64::vice::VICESnapshotVersion version_header { };
        static constexpr char kVersionMagic[13] = {
            'V', 'I', 'C', 'E', ' ', 'V', 'e', 'r', 's', 'i', 'o', 'n', '\032'
        };
        std::memcpy(version_header.id, kVersionMagic, sizeof(kVersionMagic));
        snapshot_bytes.append(
            reinterpret_cast<const char*>(&version_header),
            static_cast<qsizetype>(sizeof(version_header)));
        return snapshot_bytes;
    };

    // 1. Module length = 0 (infinite-loop regression) and module length = 21 (< 22-byte header).
    for (const uint32_t bad_length : { 0U, 21U }) {
        QByteArray snapshot_bytes = build_snapshot_prefix();
        vchar64::vice::VICESnapshotModule module_header { };
        std::memcpy(module_header.moduleName, "UNKNOWN", 8);
        module_header.length = qToLittleEndian<quint32>(bad_length);
        snapshot_bytes.append(
            reinterpret_cast<const char*>(&module_header),
            static_cast<qsizetype>(sizeof(module_header)));
        snapshot_bytes.append(64, '\x00');

        CountingBufferDevice device(snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(device);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
        // Header + optional version peek + single corrupt module header (no loop).
        QVERIFY(device.bytes_read() <= static_cast<qint64>(snapshot_bytes.size()));
    }

    // 2. Truncated C64MEM module (declares 22 + 32 bytes instead of 65,540 bytes).
    {
        QByteArray snapshot_bytes = build_snapshot_prefix();
        AppendViceModule(snapshot_bytes, "C64MEM", QByteArray(32, '\x00'));
        AppendViceModule(snapshot_bytes, "CIA2", QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x00'));
        AppendViceModule(snapshot_bytes, "VIC-II", QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00'));

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
}

void TestViceStudio::testViceSnapshotTruncatedSecondModuleRejected()
{
    QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");

    // 1. Valid C64MEM module followed by valid CIA2 and a truncated VIC-II module.
    AppendViceModule(
        snapshot_bytes,
        "C64MEM",
        QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x55'));
    AppendViceModule(
        snapshot_bytes,
        "CIA2",
        QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x03'));
    AppendViceModule(snapshot_bytes, "VIC-II", QByteArray(16, '\x11'));

    QBuffer buffer(&snapshot_bytes);
    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
        = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
    QVERIFY(!loaded.isOk());
    QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
}

void TestViceStudio::testViceSnapshotBoundaryAndErrorCases()
{
    // 1. Nonexistent path, too-small header, and invalid magic are rejected cleanly.
    {
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> missing_result
            = vchar64::vice::ViceSnapshot::loadFromFile(QStringLiteral("/nonexistent/vchar64_missing_snapshot.vsf"));
        QVERIFY(!missing_result.isOk());
        QCOMPARE(missing_result.error().code, vchar64::ErrorCode::FileOpenFailed);

        QByteArray tiny_bytes(16, '\x00');
        QBuffer tiny_buffer(&tiny_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> tiny_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(tiny_buffer);
        QVERIFY(!tiny_result.isOk());
        QCOMPARE(tiny_result.error().code, vchar64::ErrorCode::FileTooSmall);

        QByteArray bad_magic(64, 'X');
        QBuffer magic_buffer(&bad_magic);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> magic_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(magic_buffer);
        QVERIFY(!magic_result.isOk());
        QCOMPARE(magic_result.error().code, vchar64::ErrorCode::InvalidMagic);
    }

    // Build reusable valid C64MEM and VIC-II payloads.
    const QByteArray c64mem_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x2A');
    QByteArray vic2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00');
    {
        vchar64::vice::VICESnapshotVICII vic { };
        vic.registers[0x18] = 0x14U; // Screen = bank + $0400, Charset = bank + $1000.
        vic.color_ram[0] = 0xFEU; // Must be masked to 0x0E.
        std::memcpy(vic2_payload.data(), &vic, sizeof(vic));
    }

    // 2. CIA2 v1.0 exact minimum payload (sizeof(VICESnapshotCIA2) - 4) accepted; 1 byte shorter rejected.
    constexpr size_t kMinCia2Bytes = sizeof(vchar64::vice::VICESnapshotCIA2) - 4U;
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        QByteArray cia2_v10(static_cast<qsizetype>(kMinCia2Bytes), '\x00');
        cia2_v10[0] = static_cast<char>(0x02U); // VIC bank 1 -> base $4000.
        AppendViceModule(snapshot_bytes, "CIA2", cia2_v10);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshot& snapshot = *loaded.value();
        QCOMPARE(snapshot.info().detectedCharsetAddress, static_cast<uint16_t>(0x5000U));
        QCOMPARE(snapshot.info().detectedScreenRamAddress, static_cast<uint16_t>(0x4400U));
        QCOMPARE(snapshot.colorRam()[0], static_cast<uint8_t>(0x0EU));
        QCOMPARE(snapshot.ramBankData(0)[0], static_cast<uint8_t>(0x2AU));
    }
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        const QByteArray cia2_short(static_cast<qsizetype>(kMinCia2Bytes - 1U), '\x00');
        AppendViceModule(snapshot_bytes, "CIA2", cia2_short);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 3. Truncated C128MEM module rejected.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C128MEM", QByteArray(64, '\x00'));
        AppendViceModule(snapshot_bytes, "CIA2", QByteArray(static_cast<qsizetype>(kMinCia2Bytes), '\x00'));
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 4. Module declaring length past EOF rejected.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "UNKNOWN", QByteArray(16, '\x00'), 4096U);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 5. Missing CIA2 or missing VIC-II module rejected.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        AppendViceModule(snapshot_bytes, "CIA2", QByteArray(static_cast<qsizetype>(kMinCia2Bytes), '\x00'));

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
}

void TestViceStudio::testViceSnapshotBitmapD018AddressingAndInfoAtomicity()
{
    auto build_snapshot = [](
                              bool use_c128,
                              uint8_t cia2_ora,
                              uint8_t d011,
                              uint8_t d016,
                              uint8_t d018,
                              bool plant_seuck) {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix(use_c128 ? "C128" : "C64");
        if (use_c128) {
            auto memory_module = std::make_unique<vchar64::vice::VICESnapshotC128Mem>();
            std::memset(memory_module.get(), 0, sizeof(*memory_module));
            if (plant_seuck) {
                static constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";
                std::memcpy(&memory_module->ram[0x3FDC], kSeuckSignature, sizeof(kSeuckSignature) - 1U);
            }
            const QByteArray payload(
                reinterpret_cast<const char*>(memory_module.get()),
                static_cast<qsizetype>(sizeof(*memory_module)));
            AppendViceModule(snapshot_bytes, "C128MEM", payload);
        } else {
            auto memory_module = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
            std::memset(memory_module.get(), 0, sizeof(*memory_module));
            if (plant_seuck) {
                static constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";
                std::memcpy(&memory_module->ram[0x3FDC], kSeuckSignature, sizeof(kSeuckSignature) - 1U);
            }
            const QByteArray payload(
                reinterpret_cast<const char*>(memory_module.get()),
                static_cast<qsizetype>(sizeof(*memory_module)));
            AppendViceModule(snapshot_bytes, "C64MEM", payload);
        }

        vchar64::vice::VICESnapshotCIA2 cia2 { };
        cia2.ora = cia2_ora;
        AppendViceModule(
            snapshot_bytes,
            "CIA2",
            QByteArray(reinterpret_cast<const char*>(&cia2), static_cast<qsizetype>(sizeof(cia2))));

        vchar64::vice::VICESnapshotVICII vic2 { };
        vic2.registers[0x11] = d011;
        vic2.registers[0x16] = d016;
        vic2.registers[0x18] = d018;
        AppendViceModule(
            snapshot_bytes,
            "VIC-II",
            QByteArray(reinterpret_cast<const char*>(&vic2), static_cast<qsizetype>(sizeof(vic2))));
        return snapshot_bytes;
    };

    // 1a. VIC Bank 0 Bitmap Hi-Res ($D011=$3B, $D016=$08, $D018=$12 -> bitmap $0000, NOT legacy $0800).
    {
        QByteArray snapshot_bytes = build_snapshot(false, 0x03U, 0x3BU, 0x08U, 0x12U, false);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshotInfo& info = loaded.value()->info();
        QCOMPARE(info.isC128, false);
        QCOMPARE(info.isSeuck, false);
        QCOMPARE(info.vicBank, static_cast<uint8_t>(0U));
        QCOMPARE(info.detectedBitmapMode, true);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES));
        QCOMPARE(info.detectedBitmapAddress, static_cast<uint16_t>(0x0000U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x0800U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x0400U));
    }

    // 1b. VIC Bank 0 Bitmap Multicolor ($D011=$3B, $D016=$18, $D018=$1C -> bitmap $2000, NOT legacy $3000).
    {
        QByteArray snapshot_bytes = build_snapshot(false, 0x03U, 0x3BU, 0x18U, 0x1CU, false);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshotInfo& info = loaded.value()->info();
        QCOMPARE(info.detectedBitmapMode, true);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(info.detectedBitmapAddress, static_cast<uint16_t>(0x2000U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x3000U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x0400U));
    }

    // 1c. VIC Bank 1 (CIA2.ora=$02, base $4000): $D018=$12 -> $4000, $D018=$1C -> $6000.
    {
        QByteArray snapshot_low = build_snapshot(false, 0x02U, 0x3BU, 0x08U, 0x12U, false);
        QBuffer buffer_low(&snapshot_low);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> low_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer_low);
        QVERIFY(low_result.isOk());
        const vchar64::vice::ViceSnapshotInfo& info_low = low_result.value()->info();
        QCOMPARE(info_low.vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(info_low.detectedBitmapAddress, static_cast<uint16_t>(0x4000U));
        QCOMPARE(info_low.detectedCharsetAddress, static_cast<uint16_t>(0x4800U));
        QCOMPARE(info_low.detectedScreenRamAddress, static_cast<uint16_t>(0x4400U));

        QByteArray snapshot_high = build_snapshot(false, 0x02U, 0x3BU, 0x18U, 0x1CU, false);
        QBuffer buffer_high(&snapshot_high);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> high_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer_high);
        QVERIFY(high_result.isOk());
        const vchar64::vice::ViceSnapshotInfo& info_high = high_result.value()->info();
        QCOMPARE(info_high.vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(info_high.detectedBitmapAddress, static_cast<uint16_t>(0x6000U));
    }

    // 1d. Invalid VIC-II BMM=1 && ECM=1 ($D011=$7B, $D018=$1C) -> ECM mode, charset math ($3000), not bitmap ($2000).
    {
        QByteArray snapshot_bytes = build_snapshot(false, 0x03U, 0x7BU, 0x08U, 0x1CU, false);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(loaded.isOk());
        const vchar64::vice::ViceSnapshotInfo& info = loaded.value()->info();
        QCOMPARE(info.detectedBitmapMode, false);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x3000U));
    }

    // 1e. SEUCK signature precedence overrides BMM=1 addresses ($F800 / $EC00).
    {
        QByteArray snapshot_bytes = build_snapshot(false, 0x03U, 0x3BU, 0x18U, 0x1CU, true);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(loaded.isOk());
        const vchar64::vice::ViceSnapshotInfo& info = loaded.value()->info();
        QCOMPARE(info.isSeuck, true);
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0xF800U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0xEC00U));
    }

    // 2. isC128 precedence: C128MEM only -> true; C64MEM -> false.
    {
        QByteArray c128_snapshot_bytes = build_snapshot(true, 0x03U, 0x1BU, 0x08U, 0x14U, false);
        QBuffer c128_buffer(&c128_snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> c128_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(c128_buffer);
        QVERIFY(c128_result.isOk());
        QCOMPARE(c128_result.value()->info().isC128, true);

        QByteArray c64_snapshot_bytes = build_snapshot(false, 0x03U, 0x1BU, 0x08U, 0x14U, false);
        QBuffer c64_buffer(&c64_snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> c64_result
            = vchar64::vice::ViceSnapshot::loadFromDevice(c64_buffer);
        QVERIFY(c64_result.isOk());
        QCOMPARE(c64_result.value()->info().isC128, false);
    }

    // 3. Error paths return typed Result failures without producing a snapshot.
    const QByteArray c64mem_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x11');
    const QByteArray cia2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x03');
    const QByteArray vic2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00');

    // (a) Valid C64MEM + CIA2 followed by truncated VIC-II module.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        AppendViceModule(snapshot_bytes, "CIA2", cia2_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", QByteArray(16, '\x22'));
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // (b) Missing CIA2 module.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C64");
        AppendViceModule(snapshot_bytes, "C64MEM", c64mem_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // (c) Truncated C128MEM module.
    {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C128");
        AppendViceModule(snapshot_bytes, "C128MEM", QByteArray(64, '\x00'));
        AppendViceModule(snapshot_bytes, "CIA2", cia2_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);
        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // (d) Nonexistent file path via ViceSnapshot::loadFromFile().
    {
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromFile(QStringLiteral("/nonexistent/vchar64_missing_snapshot.vsf"));
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::FileOpenFailed);
    }
}

void TestViceStudio::testViceRipOnePerTileGuessedColors()
{
    auto ram = std::make_unique<std::array<uint8_t, 65536>>();
    ram->fill(0U);
    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x01U);
    std::array<uint8_t, 64> vic_regs { };

    // 1a. Standard 1x1 Text mode with unaligned charset/screen and custom Color RAM.
    {
        ram->fill(0U);
        constexpr uint32_t kScreenAddr = 0x0503U;
        constexpr uint32_t kColorAddr = 0x9001U;
        for (uint32_t i = 0U; i < 1000U; ++i) {
            (*ram)[kScreenAddr + i] = 0U;
            (*ram)[kColorAddr + i] = 0x01U;
        }
        (*ram)[kScreenAddr + 0U] = 7U;
        (*ram)[kColorAddr + 0U] = 0x05U;
        (*ram)[kScreenAddr + 20U] = 7U; // Later occurrence with different color; index 0 must win.
        (*ram)[kColorAddr + 20U] = 0x02U;
        (*ram)[kScreenAddr + 10U] = 42U;
        (*ram)[kColorAddr + 10U] = 0xFAU; // High nibble must mask to 0x0A.

        vchar64::vice::ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x1235U;
        config.screenRamAddress = static_cast<uint16_t>(kScreenAddr);
        config.colorRamAddress = static_cast<int32_t>(kColorAddr);
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        config.mapSize = QSize(40, 25);

        State state;
        const vchar64::Result<vchar64::ImportReport> rip_result
            = vchar64::vice::RipFromViceSnapshot(state, ram->data(), color_ram.data(), vic_regs.data(), config);
        QVERIFY2(rip_result.isOk(), qPrintable(rip_result.isOk() ? QString() : rip_result.errorMessage()));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(state.tileColors()[7], static_cast<uint8_t>(0x05U));
        QCOMPARE(state.tileColors()[42], static_cast<uint8_t>(0x0AU));
        QCOMPARE(state.tileColors()[99], State::TILE_COLORS_DEFAULT);
    }

    // 1b. Arbitrary Tile Table with tileCount < 256 (16 tiles) and out-of-range screen bytes.
    {
        ram->fill(0U);
        constexpr uint32_t kScreenAddr = 0x0400U;
        (*ram)[kScreenAddr + 0U] = 3U;
        color_ram[0] = 0x0EU;
        (*ram)[kScreenAddr + 1U] = 16U;
        color_ram[1] = 0x04U;
        (*ram)[kScreenAddr + 2U] = 100U;
        color_ram[2] = 0x06U;
        (*ram)[kScreenAddr + 3U] = 0xFFU;
        color_ram[3] = 0x07U;

        vchar64::vice::ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = static_cast<uint16_t>(kScreenAddr);
        config.colorRamAddress = -1;
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileTableAddress = 0x3000U;
        config.tileSize = QSize(2, 2);
        config.tileCount = 16;
        config.mapSize = QSize(20, 12);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);

        State state;
        const vchar64::Result<vchar64::ImportReport> rip_result
            = vchar64::vice::RipFromViceSnapshot(state, ram->data(), color_ram.data(), vic_regs.data(), config);
        QVERIFY2(rip_result.isOk(), qPrintable(rip_result.isOk() ? QString() : rip_result.errorMessage()));
        QCOMPARE(state.maxTiles(), 16);
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(state.tileColors()[3], static_cast<uint8_t>(0x0EU));
        QCOMPARE(state.map()[1], static_cast<uint16_t>(0U));
        QCOMPARE(state.map()[2], static_cast<uint16_t>(0U));
        QCOMPARE(state.map()[3], static_cast<uint16_t>(0U));
    }
}

void TestViceStudio::testViceSnapshotRipperModes()
{
    std::vector<uint8_t> ram(65536U, 0U);
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x21] = 0U; // Black background.
    vic_regs[0x22] = 2U; // Red multicolor 1.
    vic_regs[0x23] = 7U; // Yellow multicolor 2.
    vic_regs[0x24] = 6U; // Blue background 3.

    // 1. Arbitrary single-byte offsets + custom Color RAM address.
    const uint16_t odd_charset = 0x1235U;
    const uint16_t odd_screen = 0x0503U;
    const uint16_t odd_color = 0x9001U;
    ram[odd_charset + 8U * 3U] = 0xAAU; // Char 3 row 0.
    ram[odd_screen + 0U] = 3U; // Cell (0,0) = char 3.
    ram[odd_color + 0U] = 0x0EU; // Light blue.

    vchar64::vice::ViceRipConfig unaligned_config;
    unaligned_config.charsetOrBitmapAddress = odd_charset;
    unaligned_config.screenRamAddress = odd_screen;
    unaligned_config.colorRamAddress = static_cast<int32_t>(odd_color);
    unaligned_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    unaligned_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);

    State unaligned_state;
    const vchar64::Result<vchar64::ImportReport> unaligned_result = vchar64::vice::RipFromViceSnapshot(
        unaligned_state, ram.data(), color_ram.data(), vic_regs.data(), unaligned_config);
    QVERIFY2(unaligned_result.isOk(), qPrintable(unaligned_result.errorMessage()));
    QCOMPARE(unaligned_state.charset()[8U * 3U], uint8_t { 0xAAU });
    QCOMPARE(unaligned_state.getTileIndexFromMap(QPoint(0, 0)), 3);
    QCOMPARE(unaligned_state.getColorFromMap(QPoint(0, 0)), 0x0E);

    // 2. Arbitrary 2x2 Tile Table scanner.
    const uint16_t tile_table_address = 0x3123U;
    ram[tile_table_address + 4U] = 10U;
    ram[tile_table_address + 5U] = 11U;
    ram[tile_table_address + 6U] = 12U;
    ram[tile_table_address + 7U] = 13U;
    ram[odd_screen + 1U] = 1U; // Tile #1 at cell (1,0).

    vchar64::vice::ViceRipConfig tile_config;
    tile_config.charsetOrBitmapAddress = odd_charset;
    tile_config.screenRamAddress = odd_screen;
    tile_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    tile_config.tileTableAddress = tile_table_address;
    tile_config.tileSize = QSize(2, 2);
    tile_config.tileCount = 16;
    tile_config.mapSize = QSize(20, 12);

    State tile_state;
    const vchar64::Result<vchar64::ImportReport> tile_result = vchar64::vice::RipFromViceSnapshot(
        tile_state, ram.data(), color_ram.data(), vic_regs.data(), tile_config);
    QVERIFY2(tile_result.isOk(), qPrintable(tile_result.errorMessage()));
    QVERIFY(tile_state.isArbitraryTileLayout());
    QCOMPARE(tile_state.tileProperties().size, QSize(2, 2));
    QCOMPARE(tile_state.getTileCharIndex(1, 0, 0), 10);
    QCOMPARE(tile_state.getTileCharIndex(1, 1, 1), 13);
    QCOMPARE(tile_state.getTileIndexFromMap(QPoint(1, 0)), 1);

    // 3. Picture Rip Mode (40x25 Bitmap Multicolor).
    const uint16_t bitmap_address = 0x6000U;
    const uint16_t screen_address = 0x4000U;
    ram[bitmap_address + 0U] = 0x5AU;
    ram[screen_address + 0U] = 0x3AU; // VmxHi=3, VmxLo=10.
    color_ram[0] = 0x05U; // Green.

    vchar64::vice::ViceRipConfig picture_config;
    picture_config.charsetOrBitmapAddress = bitmap_address;
    picture_config.screenRamAddress = screen_address;
    picture_config.colorRamAddress = -1; // Hardware $D800.
    picture_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    picture_config.pictureRipMode = true;

    State picture_state;
    const vchar64::Result<vchar64::ImportReport> picture_result = vchar64::vice::RipFromViceSnapshot(
        picture_state, ram.data(), color_ram.data(), vic_regs.data(), picture_config);
    QVERIFY2(picture_result.isOk(), qPrintable(picture_result.errorMessage()));
    QCOMPARE(picture_state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(picture_state.activeCharCount(), 1000);
    QCOMPARE(picture_state.charset()[0], uint8_t { 0x5AU });
    QCOMPARE(picture_state.getScreenColorFromMap(QPoint(0, 0)), 0x3A);
    QCOMPARE(picture_state.getColorFromMap(QPoint(0, 0)), 0x05);
}

void TestViceStudio::testViceMergeCompatibilityMatrix()
{
    auto init_bitmap_state = [](State& state, State::CharacterMode mode) {
        const bool ok = state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(1000),
            QSize(40, 25),
            std::vector<State::MapBuffer> { State::MapBuffer(1000U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(1000U, 0x05U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            mode,
            State::makeDefaultTileScreenColorsBuffer(1000),
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(1000U, 0x3AU) });
        QVERIFY(ok);
    };

    auto init_arbitrary_state = [](State& state, const QSize& tile_size, int tile_count) {
        const size_t table_entries = static_cast<size_t>(tile_count)
            * static_cast<size_t>(tile_size.width())
            * static_cast<size_t>(tile_size.height());
        const bool ok = state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(tile_count),
            QSize(20, 12),
            std::vector<State::MapBuffer> { State::MapBuffer(240U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(240U, 0x0BU) },
            State::TileProperties { tile_size, 1, State::TILE_LAYOUT_ARBITRARY, tile_count },
            std::vector<uint16_t>(table_entries, 0U),
            State::CHARACTER_MODE_HIRES);
        QVERIFY(ok);
    };

    State text_1x1_formula;
    State text_2x2_formula;
    QVERIFY(text_2x2_formula.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
    State text_2x2_arbitrary;
    init_arbitrary_state(text_2x2_arbitrary, QSize(2, 2), 32);
    State bitmap_hires;
    init_bitmap_state(bitmap_hires, State::CHARACTER_MODE_BITMAP_HIRES);
    State bitmap_multicolor;
    init_bitmap_state(bitmap_multicolor, State::CHARACTER_MODE_BITMAP_MULTICOLOR);

    vchar64::ViceMergePayload payload_text_1x1;
    payload_text_1x1.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };

    vchar64::ViceMergePayload payload_bitmap;
    payload_bitmap.isBitmapSource = true;

    vchar64::ViceMergePayload payload_2x2_arbitrary;
    payload_2x2_arbitrary.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 32 };

    vchar64::ViceMergePayload payload_4x4_arbitrary;
    payload_4x4_arbitrary.tileProperties = State::TileProperties { QSize(4, 4), 1, State::TILE_LAYOUT_ARBITRARY, 16 };

    auto verify_case = [](const State& target,
                           const vchar64::ViceMergePayload& payload,
                           bool expect_charset,
                           bool expect_map,
                           bool expect_vic_colors,
                           bool expect_bg_only) {
        const vchar64::ViceMergeCompatibility compatibility = vchar64::CheckViceMergeCompatibility(target, payload);
        QCOMPARE(compatibility.canMergeCharset, expect_charset);
        QCOMPARE(compatibility.canMergeMap, expect_map);
        QCOMPARE(compatibility.canMergeVicColors, expect_vic_colors);
        QCOMPARE(compatibility.vicColorsBgOnly, expect_bg_only);
        if (!expect_charset || !expect_map || !expect_vic_colors) {
            QVERIFY(!compatibility.incompatibilityReason.isEmpty());
        } else {
            QVERIFY(compatibility.incompatibilityReason.isEmpty());
        }
    };

    verify_case(text_1x1_formula, payload_text_1x1, true, true, true, false);
    verify_case(text_1x1_formula, payload_bitmap, false, false, true, false);
    verify_case(bitmap_hires, payload_text_1x1, false, false, false, false);
    verify_case(bitmap_multicolor, payload_text_1x1, false, false, true, true);
    verify_case(text_2x2_arbitrary, payload_2x2_arbitrary, true, true, true, false);
    verify_case(text_2x2_formula, payload_2x2_arbitrary, true, false, true, false);
    verify_case(text_1x1_formula, payload_2x2_arbitrary, true, false, true, false);
    verify_case(text_2x2_arbitrary, payload_text_1x1, true, false, true, false);
    verify_case(text_2x2_arbitrary, payload_4x4_arbitrary, true, false, true, false);
}

void TestViceStudio::testApplyViceMergeToStateEndToEndAndUndoRedo()
{
    // 1. Pre-validation failure modes (zero undo commands pushed, state unchanged).
    {
        State target;
        target.clearUndoStack();
        vchar64::ViceMergePayload payload;
        payload.charset = State::CharsetBuffer(State::CHAR_BUFFER_SIZE, 0x55U);
        payload.mapSize = QSize(40, 25);
        payload.mapCells.assign(1000U, 1U);
        payload.colorCells.assign(1000U, 0x0EU);

        vchar64::ViceMergeSelection empty_selection;
        const vchar64::Result<vchar64::ImportReport> empty_result
            = vchar64::ApplyViceMergeToState(target, payload, empty_selection);
        QVERIFY(!empty_result.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bitmap_payload = payload;
        bitmap_payload.isBitmapSource = true;
        vchar64::ViceMergeSelection charset_selection;
        charset_selection.importCharset = true;
        const vchar64::Result<vchar64::ImportReport> bitmap_source_result
            = vchar64::ApplyViceMergeToState(target, bitmap_payload, charset_selection);
        QVERIFY(!bitmap_source_result.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        State bitmap_hires_target;
        QVERIFY(bitmap_hires_target.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(1000),
            QSize(40, 25),
            std::vector<State::MapBuffer> { State::MapBuffer(1000U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(1000U, 0x05U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::makeDefaultTileScreenColorsBuffer(1000),
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(1000U, 0x10U) }));
        bitmap_hires_target.clearUndoStack();
        const vchar64::Result<vchar64::ImportReport> bitmap_target_charset_result
            = vchar64::ApplyViceMergeToState(bitmap_hires_target, payload, charset_selection);
        QVERIFY(!bitmap_target_charset_result.isOk());
        QCOMPARE(bitmap_hires_target.undoStack()->count(), 0);

        vchar64::ViceMergeSelection vic_colors_selection;
        vic_colors_selection.importVicColors = true;
        const vchar64::Result<vchar64::ImportReport> bitmap_hires_vic_result
            = vchar64::ApplyViceMergeToState(bitmap_hires_target, payload, vic_colors_selection);
        QVERIFY(!bitmap_hires_vic_result.isOk());
        QCOMPARE(bitmap_hires_target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bad_charset_payload = payload;
        bad_charset_payload.charset.assign(1024U, 0xAAU);
        const vchar64::Result<vchar64::ImportReport> bad_charset_result
            = vchar64::ApplyViceMergeToState(target, bad_charset_payload, charset_selection);
        QVERIFY(!bad_charset_result.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bad_map_payload = payload;
        bad_map_payload.mapCells.assign(100U, 0U);
        vchar64::ViceMergeSelection map_add_selection;
        map_add_selection.importMap = true;
        map_add_selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        const vchar64::Result<vchar64::ImportReport> bad_map_result
            = vchar64::ApplyViceMergeToState(target, bad_map_payload, map_add_selection);
        QVERIFY(!bad_map_result.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        State formula_2x2;
        QVERIFY(formula_2x2.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        formula_2x2.clearUndoStack();
        vchar64::ViceMergePayload arbitrary_2x2_payload = payload;
        arbitrary_2x2_payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 32 };
        const vchar64::Result<vchar64::ImportReport> formula_result
            = vchar64::ApplyViceMergeToState(formula_2x2, arbitrary_2x2_payload, map_add_selection);
        QVERIFY(!formula_result.isOk());
        QCOMPARE(formula_2x2.undoStack()->count(), 0);

        State full_maps_state;
        std::vector<State::MapBuffer> maps_255(static_cast<size_t>(State::kMaxMaps), State::MapBuffer(1U, 0U));
        std::vector<State::ColorMapBuffer> colors_255(static_cast<size_t>(State::kMaxMaps), State::ColorMapBuffer(1U, 0x0BU));
        QVERIFY(full_maps_state.replaceMaps(QSize(1, 1), std::move(maps_255), std::move(colors_255)));
        full_maps_state.clearUndoStack();
        const vchar64::Result<vchar64::ImportReport> max_maps_result
            = vchar64::ApplyViceMergeToState(full_maps_state, payload, map_add_selection);
        QVERIFY(!max_maps_result.isOk());
        QCOMPARE(full_maps_state.undoStack()->count(), 0);
    }

    // 1h. kReplaceActiveMap exceeding kMaxTotalMapCells.
    {
        State near_cap_state;
        const size_t full_4096_cells = 4096U * 4096U;
        const size_t almost_4096_cells = 4096U * 4095U;
        std::vector<QSize> variable_sizes {
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4095),
            QSize(40, 25),
        };
        std::vector<State::MapBuffer> variable_maps;
        variable_maps.reserve(5U);
        variable_maps.emplace_back(full_4096_cells, 0U);
        variable_maps.emplace_back(full_4096_cells, 0U);
        variable_maps.emplace_back(full_4096_cells, 0U);
        variable_maps.emplace_back(almost_4096_cells, 0U);
        variable_maps.emplace_back(1000U, 0U);
        QVERIFY(near_cap_state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            std::move(variable_sizes),
            std::move(variable_maps),
            std::vector<State::ColorMapBuffer> { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_HIRES));
        near_cap_state.setMapIndex(4);
        near_cap_state.clearUndoStack();

        vchar64::ViceMergePayload too_big_replace;
        too_big_replace.mapSize = QSize(100, 50);
        too_big_replace.mapCells.assign(5000U, 0U);
        vchar64::ViceMergeSelection replace_selection;
        replace_selection.importMap = true;
        replace_selection.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;
        const vchar64::Result<vchar64::ImportReport> cap_result
            = vchar64::ApplyViceMergeToState(near_cap_state, too_big_replace, replace_selection);
        QVERIFY(!cap_result.isOk());
        QCOMPARE(near_cap_state.undoStack()->count(), 0);
        QCOMPARE(near_cap_state.getMapSize(4), QSize(40, 25));
    }

    // 2. Scenario D: Charset-only merge preserves metadata & maps, single undo restores original.
    {
        State target;
        target.setCharMaterialDirect(5, 7U);
        target.setTileTagDirect(3, 42U);
        target.setTileNameDirect(3, QStringLiteral("Wall"));
        target.clearUndoStack();

        const State::CharsetBuffer original_charset = target.charset();
        const State::MapBuffer original_map = target.map();

        vchar64::ViceMergePayload payload;
        payload.charset.assign(State::CHAR_BUFFER_SIZE, 0xA5U);
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;

        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.charset(), payload.charset);
        QCOMPARE(target.getCharMaterial(5), uint8_t { 7U });
        QCOMPARE(target.getTileTag(3), uint8_t { 42U });
        QCOMPARE(target.getTileName(3), QStringLiteral("Wall"));
        QCOMPARE(target.map(), original_map);

        target.undo();
        QCOMPARE(target.charset(), original_charset);
    }

    // 3. Scenario E: Map (kAddNewMapTab 40x25) + VIC Colors & command ordering.
    {
        State target;
        QVERIFY(target.replaceMap(
            QSize(40, 200),
            State::MapBuffer(8000U, 2U),
            State::ColorMapBuffer(8000U, 0x0CU)));
        target.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        target.setPenColorDirect(State::PEN_MULTICOLOR1, 3U);
        target.setPenColorDirect(State::PEN_MULTICOLOR2, 4U);
        target.setPenColorDirect(State::PEN_FOREGROUND, 14U);
        target.setPenColorDirect(State::PEN_BACKGROUND3, 5U);
        State::MapColorOverride map0_override;
        map0_override.enabled = true;
        map0_override.penColors = { 2U, 2U, 2U, 2U, 2U };
        target.setMapColorOverrideDirect(0, map0_override);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.mapSize = QSize(40, 25);
        payload.mapCells.assign(1000U, 10U);
        payload.mapCells[0] = 999U;
        payload.colorCells.assign(1000U, 0x07U);
        payload.vicBgColors = { 6U, 14U, 1U, 11U };

        vchar64::ViceMergeSelection selection;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.newMapName = QStringLiteral("Level 2");
        selection.importVicColors = true;

        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.getMapSize(0), QSize(40, 200));
        QCOMPARE(target.getMapSize(1), QSize(40, 25));
        QCOMPARE(target.getMapName(1), QStringLiteral("Level 2"));
        QCOMPARE(target.getTileIndexFromMap(1, QPoint(0, 0)), target.maxTiles() - 1);

        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 6U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 14U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 1U });
        QCOMPARE(target.basePenColor(State::PEN_FOREGROUND), uint8_t { 14U });
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND3), uint8_t { 11U });
        QCOMPARE(target.mapColorOverride(0), map0_override);

        const QImage map0_image = DocumentImageRenderer::renderMap(target, 0, false);
        const QImage map1_image = DocumentImageRenderer::renderMap(target, 1, false);
        QCOMPARE(map0_image.size(), QSize(320, 1600));
        QCOMPARE(map1_image.size(), QSize(320, 200));

        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        QCOMPARE(target.getMapIndex(), 0);
        QCOMPARE(target.getMapSize(), QSize(40, 200));
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 0U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 3U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 4U });
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND3), uint8_t { 5U });

        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.getMapSize(1), QSize(40, 25));
        QCOMPARE(target.getMapName(1), QStringLiteral("Level 2"));
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 6U });
    }

    // 4. Scenario F: Map (kReplaceActiveMap 40x25) on 40x200 active Map 0 + untouched Map 1 (30x30).
    {
        State target;
        std::vector<QSize> sizes { QSize(40, 200), QSize(30, 30) };
        State::MapBuffer map0_original(8000U, 3U);
        map0_original[7999] = 77U;
        State::ColorMapBuffer color0_original(8000U, 0x09U);
        color0_original[7999] = 0x0EU;
        std::vector<State::MapBuffer> maps { map0_original, State::MapBuffer(900U, 4U) };
        std::vector<State::ColorMapBuffer> colors { color0_original, State::ColorMapBuffer(900U, 0x05U) };
        QVERIFY(target.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            std::move(sizes),
            std::move(maps),
            std::move(colors),
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_HIRES));
        target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.mapSize = QSize(40, 25);
        payload.mapCells.assign(1000U, 15U);
        payload.mapCells[0] = 42U;
        payload.colorCells.assign(500U, 0x0CU);

        vchar64::ViceMergeSelection selection;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.getMapSize(0), QSize(40, 25));
        QCOMPARE(target.getMapSize(1), QSize(30, 30));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 42);
        QCOMPARE(target.colorMapAt(0)[0], uint8_t { 0x0CU });
        QCOMPARE(target.colorMapAt(0)[499], uint8_t { 0x0CU });
        QCOMPARE(target.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);

        target.undo();
        QCOMPARE(target.getMapSize(0), QSize(40, 200));
        QCOMPARE(target.mapAt(0), map0_original);
        QCOMPARE(target.colorMapAt(0), color0_original);
        QCOMPARE(target.getMapSize(1), QSize(30, 30));
    }

    // 5. Scenario G: Bitmap Multicolor target merges ONLY $D021.
    {
        State target;
        QVERIFY(target.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(1000),
            QSize(40, 25),
            std::vector<State::MapBuffer> { State::MapBuffer(1000U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(1000U, 0x05U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::makeDefaultTileScreenColorsBuffer(1000),
            std::vector<State::ScreenColorMapBuffer> { State::ScreenColorMapBuffer(1000U, 0x3AU) }));
        target.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        target.setPenColorDirect(State::PEN_MULTICOLOR1, 3U);
        target.setPenColorDirect(State::PEN_MULTICOLOR2, 4U);
        target.setPenColorDirect(State::PEN_BACKGROUND3, 5U);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.vicBgColors = { 6U, 1U, 2U, 7U };

        vchar64::ViceMergeSelection selection;
        selection.importVicColors = true;

        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 6U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 3U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 4U });
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND3), uint8_t { 5U });
        QCOMPARE(target.getScreenColorFromMap(QPoint(0, 0)), 0x3A);

        target.undo();
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 0U });
    }

    // 6. Scenario H: Identical charset/VIC no-op.
    {
        State identical_state;
        identical_state.clearUndoStack();
        QVERIFY(identical_state.undoStack()->isClean());

        vchar64::ViceMergePayload identical_payload;
        identical_payload.charset = identical_state.charset();
        identical_payload.vicBgColors = {
            static_cast<uint8_t>(identical_state.getColorForPen(State::PEN_BACKGROUND)),
            static_cast<uint8_t>(identical_state.getColorForPen(State::PEN_MULTICOLOR1)),
            static_cast<uint8_t>(identical_state.getColorForPen(State::PEN_MULTICOLOR2)),
            static_cast<uint8_t>(identical_state.getColorForPen(State::PEN_BACKGROUND3)),
        };

        vchar64::ViceMergeSelection charset_only_selection;
        charset_only_selection.importCharset = true;
        const vchar64::Result<vchar64::ImportReport> same_charset_result
            = vchar64::ApplyViceMergeToState(identical_state, identical_payload, charset_only_selection);
        QVERIFY2(same_charset_result.isOk(), qPrintable(same_charset_result.errorMessage()));
        QCOMPARE(identical_state.undoStack()->count(), 0);
        QVERIFY(identical_state.undoStack()->isClean());

        charset_only_selection.importVicColors = true;
        const vchar64::Result<vchar64::ImportReport> same_both_result
            = vchar64::ApplyViceMergeToState(identical_state, identical_payload, charset_only_selection);
        QVERIFY2(same_both_result.isOk(), qPrintable(same_both_result.errorMessage()));
        QCOMPARE(identical_state.undoStack()->count(), 0);
        QVERIFY(identical_state.undoStack()->isClean());
    }
}

void TestViceStudio::testViceRamboFullAssetRipAndMapScanner()
{
    const QString rambo_path = SourcePath(QStringLiteral("tests/rambo-hiscores.vsf"));
    QVERIFY2(QFile::exists(rambo_path), qPrintable(rambo_path));

    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
        = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
    const vchar64::vice::ViceSnapshot& snapshot = *loaded.value();
    const uint8_t* const ram = snapshot.ramBankData(0);
    std::array<uint8_t, 64> vic_regs = snapshot.rawVicRegisters();
    const uint16_t screen_address = snapshot.info().detectedScreenRamAddress;

    const int estimated_height = vchar64::EstimateViceMapHeight(ram, 0xE000U, 16, 67, false);
    QCOMPARE(estimated_height, 238);

    const std::vector<std::pair<int, int>> excludes {
        { 0xD000, State::CHAR_BUFFER_SIZE },
        { 0xEF00, 68 * 64 },
    };
    const std::vector<vchar64::ViceMapCandidate> candidates
        = vchar64::ScanViceMapCandidates(ram, 67, excludes, 12);
    QVERIFY(!candidates.empty());

    bool found_rambo_e000_w16 = false;
    for (const vchar64::ViceMapCandidate& candidate : candidates) {
        if (candidate.address == 0xE000U && candidate.width == 16 && candidate.height == 238) {
            found_rambo_e000_w16 = true;
            break;
        }
    }
    QVERIFY2(found_rambo_e000_w16, "Expected Rambo $E000 (16x238) candidate from ScanViceMapCandidates()");

    vchar64::vice::ViceRipConfig config;
    config.charsetOrBitmapAddress = 0xD000U;
    config.screenRamAddress = screen_address;
    config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    config.tileTableAddress = 0xEF00U;
    config.tileSize = QSize(8, 8);
    config.tileCount = 68;
    config.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
    config.mapRamAddress = 0xE000;
    config.mapSize = QSize(16, 238);
    config.mapLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;

    vic_regs[0x21U] = 11U;
    vic_regs[0x22U] = 0U;
    vic_regs[0x23U] = 8U;

    State state;
    const vchar64::Result<vchar64::ImportReport> rip_result = vchar64::vice::RipFromViceSnapshot(
        state,
        ram,
        snapshot.colorRam().data(),
        vic_regs.data(),
        config);
    QVERIFY2(rip_result.isOk(), qPrintable(rip_result.errorMessage()));
    QCOMPARE(state.getTileProperties().size, QSize(8, 8));
    QCOMPARE(state.getTileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(state.maxTiles(), 68);
    QCOMPARE(state.getMapSize(), QSize(16, 238));

    QCOMPARE(state.getTileCharIndex(0, 2, 0), 0x00);
    QCOMPARE(state.getTileCharIndex(0, 3, 0), 0x01);
    QCOMPARE(state.getTileCharIndex(0, 4, 0), 0x02);
    QCOMPARE(state.getTileCharIndex(0, 5, 0), 0x03);
    QCOMPARE(state.getTileCharIndex(0, 6, 0), 0x04);

    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 0x1C);
    QCOMPARE(state.getTileIndexFromMap(QPoint(11, 0)), 0x1E);
    QCOMPARE(state.getTileIndexFromMap(QPoint(15, 0)), 0x1C);

    const vchar64::ViceTileMicroAtlas atlas = vchar64::BuildViceTileMicroAtlas(state);
    QCOMPARE(atlas.tiles.size(), size_t { 68U });
    const QImage thumbnail = vchar64::RenderViceMapCandidateThumbnail(
        atlas,
        ram,
        0xE000U,
        16,
        238,
        vchar64::vice::ViceMapLayout::kRowMajorFlipY,
        false,
        136,
        96);
    QVERIFY(!thumbnail.isNull());
    QVERIFY(thumbnail.width() >= 24 && thumbnail.width() <= 136);
    QVERIFY(thumbnail.height() >= 24 && thumbnail.height() <= 96);
}

void TestViceStudio::testViceExtendedTileMapColorsAndMaterialsRip()
{
    std::vector<uint8_t> ram(65536U, 0U);
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };

    for (int tile_index = 0; tile_index < 4; ++tile_index) {
        ram[static_cast<size_t>(0x3000 + 0 * 4 + tile_index)] = static_cast<uint8_t>(10 + tile_index);
        ram[static_cast<size_t>(0x3000 + 1 * 4 + tile_index)] = static_cast<uint8_t>(20 + tile_index);
        ram[static_cast<size_t>(0x3000 + 2 * 4 + tile_index)] = static_cast<uint8_t>(30 + tile_index);
        ram[static_cast<size_t>(0x3000 + 3 * 4 + tile_index)] = static_cast<uint8_t>(40 + tile_index);
    }

    for (int i = 0; i < 256; ++i) {
        const uint8_t color = static_cast<uint8_t>((i + 1) & 0x0F);
        const uint8_t material = static_cast<uint8_t>((i + 3) & 0x0F);
        ram[static_cast<size_t>(0x3800 + i)] = static_cast<uint8_t>((material << 4U) | color);
    }

    static constexpr std::array<uint16_t, 6> kColumnMajorCells = { 1U, 2U, 3U, 0U, 2U, 1U };
    for (size_t i = 0U; i < kColumnMajorCells.size(); ++i) {
        ram[0x4000U + i * 2U] = static_cast<uint8_t>(kColumnMajorCells[i] & 0xFFU);
        ram[0x4000U + i * 2U + 1U] = static_cast<uint8_t>((kColumnMajorCells[i] >> 8U) & 0xFFU);
    }

    vchar64::vice::ViceRipConfig config;
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    config.tileTableAddress = 0x3000U;
    config.tileSize = QSize(2, 2);
    config.tileCount = 4;
    config.tileLayout = vchar64::vice::ViceTileLayout::kPlanarRowMajor;
    config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    config.tileOrCharColorRamAddress = 0x3800;
    config.charMaterialsRamAddress = 0x3800;
    config.charMaterialsHighNibble = true;
    config.mapRamAddress = 0x4000;
    config.mapSize = QSize(3, 2);
    config.mapLayout = vchar64::vice::ViceMapLayout::kColumnMajor;
    config.map16BitLE = true;

    State state;
    const vchar64::Result<vchar64::ImportReport> rip_result = vchar64::vice::RipFromViceSnapshot(
        state,
        ram.data(),
        color_ram.data(),
        vic_regs.data(),
        config);
    QVERIFY2(rip_result.isOk(), qPrintable(rip_result.errorMessage()));

    QCOMPARE(state.getTileCharIndex(2, 0, 0), 12);
    QCOMPARE(state.getTileCharIndex(2, 1, 0), 22);
    QCOMPARE(state.getTileCharIndex(2, 0, 1), 32);
    QCOMPARE(state.getTileCharIndex(2, 1, 1), 42);

    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 1);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 3);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 0);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 0)), 2);
    QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 1);

    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.getColorForPenForChar(State::PEN_FOREGROUND, 0), 1);
    QCOMPARE(state.getColorForPenForChar(State::PEN_FOREGROUND, 5), 6);
    QCOMPARE(state.getCharMaterial(0), uint8_t { 3U });
    QCOMPARE(state.getCharMaterial(5), uint8_t { 8U });
}

void TestViceStudio::testViceMergeTilesetMaterialsAndMapSingleUndo()
{
    State target;
    target.setCharMaterialDirect(0, 11U);
    target.setCharMaterialDirect(1, 12U);
    const State::TileProperties original_tile_properties = target.getTileProperties();
    const std::vector<uint8_t> original_materials = target.charMaterials();
    target.clearUndoStack();

    vchar64::ViceMergePayload payload;
    payload.charset = State::makeDefaultCharsetBuffer(256);
    payload.charset[0] = 0xAAU;
    payload.tileProperties = State::TileProperties {
        QSize(8, 8),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        68
    };
    payload.tileTable.resize(68U * 64U, 0U);
    payload.tileTable[0] = 0x1EU;
    payload.tileTable[64] = 0x2AU;
    payload.tileColors.assign(68U, 5U);
    payload.tileColors[0] = 13U;
    payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
    payload.hasExplicitTileOrCharColors = true;
    payload.charMaterials.assign(256U, 0U);
    payload.charMaterials[0] = 7U;
    payload.charMaterials[2] = 9U;
    payload.mapSize = QSize(16, 24);
    payload.mapCells.assign(16U * 24U, 1U);
    payload.mapCells[0] = 67U;

    const vchar64::ViceMergeCompatibility compatibility = vchar64::CheckViceMergeCompatibility(target, payload);
    QVERIFY(compatibility.canMergeTileset);
    QVERIFY(compatibility.canMergeMaterials);
    QVERIFY(!compatibility.canMergeMap);
    QVERIFY(compatibility.canMergeMapIfTilesetImported);

    vchar64::ViceMergeSelection map_only_selection;
    map_only_selection.importMap = true;
    QVERIFY(!vchar64::ApplyViceMergeToState(target, payload, map_only_selection).isOk());
    QCOMPARE(target.undoStack()->count(), 0);

    vchar64::ViceMergeSelection full_selection;
    full_selection.importCharset = true;
    full_selection.importTileset = true;
    full_selection.importMaterials = true;
    full_selection.importMap = true;
    full_selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
    full_selection.newMapName = QStringLiteral("Rambo");

    const vchar64::Result<vchar64::ImportReport> merge_result
        = vchar64::ApplyViceMergeToState(target, payload, full_selection);
    QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
    QCOMPARE(target.undoStack()->count(), 1);
    QCOMPARE(target.getTileProperties().size, QSize(8, 8));
    QCOMPARE(target.maxTiles(), 68);
    QCOMPARE(target.getTileCharIndex(1, 0, 0), 0x2A);
    QCOMPARE(target.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
    QCOMPARE(target.getColorForPen(State::PEN_FOREGROUND, 0), 13);
    QCOMPARE(target.getCharMaterial(0), uint8_t { 7U });
    QCOMPARE(target.getCharMaterial(2), uint8_t { 9U });
    QCOMPARE(target.getMapCount(), 2);
    QCOMPARE(target.getMapSize(1), QSize(16, 24));
    QCOMPARE(target.getTileIndexFromMap(1, QPoint(0, 0)), 67);

    vchar64::ViceMergeSelection noop_selection;
    noop_selection.importTileset = true;
    noop_selection.importMaterials = true;
    const vchar64::Result<vchar64::ImportReport> noop_result
        = vchar64::ApplyViceMergeToState(target, payload, noop_selection);
    QVERIFY2(noop_result.isOk(), qPrintable(noop_result.errorMessage()));
    QCOMPARE(target.undoStack()->count(), 1);

    target.undo();
    QCOMPARE(target.getTileProperties(), original_tile_properties);
    QCOMPARE(target.charMaterials(), original_materials);
    QCOMPARE(target.getMapCount(), 1);
    QCOMPARE(target.getMapSize(0), QSize(40, 25));
}

void TestViceStudio::testViceSnapshotC128MultiBankAndFromRawMemory()
{
    const QByteArray cia2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x03');
    QByteArray vic2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00');
    {
        vchar64::vice::VICESnapshotVICII vic { };
        vic.registers[0x11] = 0x1BU;
        vic.registers[0x16] = 0x08U;
        vic.registers[0x18] = 0x14U;
        vic.color_ram[0] = 0xF9U;
        std::memcpy(vic2_payload.data(), &vic, sizeof(vic));
    }

    // 1. C128 2-bank (128 KiB) synthetic .vsf: exact payload 11 + 2 * 65536 = 131,083 bytes.
    {
        QByteArray c128_2bank(static_cast<qsizetype>(vchar64::vice::kMinC128MemPayloadBytes), '\x00');
        c128_2bank[11 + 0x0100] = static_cast<char>(0xA1U); // Bank 0 signature.
        c128_2bank[11 + 0xFFFF] = static_cast<char>(0xB2U);
        c128_2bank[11 + 65536 + 0x0200] = static_cast<char>(0xC3U); // Bank 1 signature.
        c128_2bank[11 + 65536 + 0xFFFE] = static_cast<char>(0xD4U);

        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C128");
        AppendViceModule(snapshot_bytes, "C128MEM", c128_2bank);
        AppendViceModule(snapshot_bytes, "CIA2", cia2_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer, QStringLiteral("c128_2bank.vsf"));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshot& snapshot = *loaded.value();
        QCOMPARE(snapshot.ramBankCount(), 2);
        QCOMPARE(snapshot.info().isC128, true);
        QCOMPARE(snapshot.isLiveCapture(), false);
        QCOMPARE(snapshot.sourceLabel(), QStringLiteral("c128_2bank.vsf"));
        QCOMPARE(snapshot.isRamBankNonEmpty(0), true);
        QCOMPARE(snapshot.isRamBankNonEmpty(1), true);
        QCOMPARE(snapshot.isRamBankNonEmpty(2), false);
        QCOMPARE(snapshot.isRamBankNonEmpty(-1), false);
        QCOMPARE(snapshot.ramBankData(0)[0x0100], static_cast<uint8_t>(0xA1U));
        QCOMPARE(snapshot.ramBankData(0)[0xFFFF], static_cast<uint8_t>(0xB2U));
        QCOMPARE(snapshot.ramBankData(1)[0x0200], static_cast<uint8_t>(0xC3U));
        QCOMPARE(snapshot.ramBankData(1)[0xFFFE], static_cast<uint8_t>(0xD4U));
        QCOMPARE(snapshot.colorRam()[0], static_cast<uint8_t>(0x09U));
    }

    // 2. Real 4-bank (256 KiB) C128 fixture (tests/the_race_128_vice3.vsf) + Bank 1 non-zero count.
    {
        const QString c128_path = SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf"));
        QVERIFY2(QFileInfo::exists(c128_path), qPrintable(c128_path));
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromFile(c128_path);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshot& snapshot = *loaded.value();
        QCOMPARE(snapshot.ramBankCount(), 4);
        QCOMPARE(snapshot.info().isC128, true);
        QCOMPARE(snapshot.isLiveCapture(), false);
        QCOMPARE(snapshot.isRamBankNonEmpty(0), true);
        QCOMPARE(snapshot.isRamBankNonEmpty(1), true);

        const uint8_t* const bank1 = snapshot.ramBankData(1);
        int bank1_non_zero = 0;
        for (size_t i = 0U; i < vchar64::vice::kViceRamBankBytes; ++i) {
            if (bank1[i] != 0U) {
                ++bank1_non_zero;
            }
        }
        QCOMPARE(bank1_non_zero, 32817);
    }

    // 2b. Synthetic 4-bank C128 with empty Bank 2 and non-empty Bank 3.
    {
        QByteArray c128_4bank(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC128Mem)), '\x00');
        c128_4bank[11 + 0x0010] = static_cast<char>(0x11U); // Bank 0.
        c128_4bank[11 + 65536 + 0x0020] = static_cast<char>(0x22U); // Bank 1.
        // Bank 2 stays all zero.
        c128_4bank[11 + 3 * 65536 + 0x0030] = static_cast<char>(0x44U); // Bank 3.

        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C128");
        AppendViceModule(snapshot_bytes, "C128MEM", c128_4bank);
        AppendViceModule(snapshot_bytes, "CIA2", cia2_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(loaded.isOk());
        const vchar64::vice::ViceSnapshot& snapshot = *loaded.value();
        QCOMPARE(snapshot.ramBankCount(), 4);
        QCOMPARE(snapshot.isRamBankNonEmpty(0), true);
        QCOMPARE(snapshot.isRamBankNonEmpty(1), true);
        QCOMPARE(snapshot.isRamBankNonEmpty(2), false);
        QCOMPARE(snapshot.isRamBankNonEmpty(3), true);
        QCOMPARE(snapshot.ramBankData(3)[0x0030], static_cast<uint8_t>(0x44U));
    }

    // 3. Truncated C128MEM rejection: 64 bytes AND 131,082 bytes (1 byte short of 2 banks).
    for (const qsizetype bad_size : { qsizetype { 64 }, static_cast<qsizetype>(vchar64::vice::kMinC128MemPayloadBytes - 1) }) {
        QByteArray snapshot_bytes = MakeViceHeaderPrefix("C128");
        AppendViceModule(snapshot_bytes, "C128MEM", QByteArray(bad_size, '\x55'));
        AppendViceModule(snapshot_bytes, "CIA2", cia2_payload);
        AppendViceModule(snapshot_bytes, "VIC-II", vic2_payload);

        QBuffer buffer(&snapshot_bytes);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(buffer);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 4. ViceSnapshot::fromRawMemory(...) (Phase 2 Contract Readiness).
    {
        // 4a. Valid 1-bank C64 dump with Bitmap Multicolor, CIA2 bank 1, SEUCK signature, and unmasked Color RAM.
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        banks[0].fill(0U);
        static constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";
        std::memcpy(&banks[0][0x3FDC], kSeuckSignature, sizeof(kSeuckSignature) - 1U);
        banks[0][0x2000] = 0xE7U;

        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0xF5U);
        std::array<uint8_t, 64> vic_registers { };
        vic_registers[0x11] = 0x3BU; // BMM=1, ECM=0.
        vic_registers[0x16] = 0x18U; // MCM=1.
        vic_registers[0x18] = 0x1CU; // Bitmap offset $2000, Screen offset $0400.

        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> live_c64
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks,
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x02U, // Bank 1 ($4000).
                /*isC128=*/false,
                QStringLiteral("VICE Live"));
        QVERIFY2(live_c64.isOk(), qPrintable(live_c64.isOk() ? QString() : live_c64.errorMessage()));
        const vchar64::vice::ViceSnapshot& snapshot = *live_c64.value();
        QCOMPARE(snapshot.isLiveCapture(), true);
        QCOMPARE(snapshot.ramBankCount(), 1);
        QCOMPARE(snapshot.sourceLabel(), QStringLiteral("VICE Live"));
        QCOMPARE(snapshot.info().isC128, false);
        QCOMPARE(snapshot.info().isSeuck, true);
        QCOMPARE(snapshot.info().vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(snapshot.info().detectedBitmapMode, true);
        QCOMPARE(snapshot.info().detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(snapshot.info().detectedBitmapAddress, static_cast<uint16_t>(0x6000U));
        QCOMPARE(snapshot.info().detectedCharsetAddress, static_cast<uint16_t>(0xF800U));
        QCOMPARE(snapshot.info().detectedScreenRamAddress, static_cast<uint16_t>(0xEC00U));
        for (const uint8_t color_byte : snapshot.colorRam()) {
            QCOMPARE(color_byte, static_cast<uint8_t>(0x05U));
        }

        // Non-SEUCK C64 live dump verifies exact $D018 charset/screen decoding parity.
        banks[0][0x3FDC] = 0x00U;
        vic_registers[0x11] = 0x1BU; // Text mode.
        vic_registers[0x16] = 0x18U; // Text Multicolor.
        vic_registers[0x18] = 0x26U; // Screen = bank + $0800, Charset = bank + $1800.
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> live_text
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks, color_ram, vic_registers, 0x01U, false, QStringLiteral("Live Text"));
        QVERIFY(live_text.isOk());
        QCOMPARE(live_text.value()->info().isSeuck, false);
        QCOMPARE(live_text.value()->info().vicBank, static_cast<uint8_t>(2U)); // $8000.
        QCOMPARE(live_text.value()->info().detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        QCOMPARE(live_text.value()->info().detectedCharsetAddress, static_cast<uint16_t>(0x9800U));
        QCOMPARE(live_text.value()->info().detectedScreenRamAddress, static_cast<uint16_t>(0x8800U));

        // 4b. Valid 2-bank and 4-bank C128 live dumps.
        std::vector<std::array<uint8_t, 65536>> banks2(2U);
        banks2[0].fill(0U);
        banks2[1].fill(0U);
        banks2[1][42] = 0x99U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> live_c128_2
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks2, color_ram, vic_registers, 0x03U, true, QStringLiteral("C128 Live 2B"));
        QVERIFY(live_c128_2.isOk());
        QCOMPARE(live_c128_2.value()->ramBankCount(), 2);
        QCOMPARE(live_c128_2.value()->info().isC128, true);
        QCOMPARE(live_c128_2.value()->isRamBankNonEmpty(0), false);
        QCOMPARE(live_c128_2.value()->isRamBankNonEmpty(1), true);

        std::vector<std::array<uint8_t, 65536>> banks4(4U);
        for (std::array<uint8_t, 65536>& bank : banks4) {
            bank.fill(0U);
        }
        banks4[0][0] = 1U;
        banks4[3][65535] = 2U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> live_c128_4
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks4, color_ram, vic_registers, 0x03U, true, QStringLiteral("C128 Live 4B"));
        QVERIFY(live_c128_4.isOk());
        QCOMPARE(live_c128_4.value()->ramBankCount(), 4);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(0), true);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(1), false);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(2), false);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(3), true);

        // 4c. Invalid bank counts (0 and 5) reject with InvalidDimensions.
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> bad_empty
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                { }, color_ram, vic_registers, 0x03U, false, QStringLiteral("Empty"));
        QVERIFY(!bad_empty.isOk());
        QCOMPARE(bad_empty.error().code, vchar64::ErrorCode::InvalidDimensions);

        std::vector<std::array<uint8_t, 65536>> banks5(5U);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> bad_five
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks5, color_ram, vic_registers, 0x03U, true, QStringLiteral("TooMany"));
        QVERIFY(!bad_five.isOk());
        QCOMPARE(bad_five.error().code, vchar64::ErrorCode::InvalidDimensions);

        // 5. ViceSnapshot overload of RipFromViceSnapshot: verifies ramBank=1 selection,
        //    palette override application, AND unconditional PEN_FOREGROUND reset when
        //    re-ripping onto the same State with overrides cleared (no stale PEN_FOREGROUND leak).
        banks2[0][0x2000] = 0xAAU;
        banks2[1][0x2000] = 0x55U;
        vic_registers[0x21] = 0x02U;
        vic_registers[0x22] = 0x03U;
        vic_registers[0x23] = 0x04U;
        vic_registers[0x24] = 0x05U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> rip_snapshot_result
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                banks2, color_ram, vic_registers, 0x03U, true, QStringLiteral("C128 Rip Target"));
        QVERIFY(rip_snapshot_result.isOk());

        State reused_state;
        vchar64::vice::ViceRipConfig bank1_config;
        bank1_config.ramBank = 1;
        bank1_config.charsetOrBitmapAddress = 0x2000U;
        bank1_config.screenRamAddress = 0x0400U;
        bank1_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        bank1_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);

        vchar64::vice::VicePaletteOverrides palette_override;
        palette_override.vicBgColors = std::array<uint8_t, 4> { 9U, 8U, 7U, 6U };
        palette_override.globalForeground = 14U;

        const vchar64::Result<vchar64::ImportReport> bank1_rip_result = vchar64::vice::RipFromViceSnapshot(
            reused_state, *rip_snapshot_result.value(), bank1_config, palette_override);
        QVERIFY2(bank1_rip_result.isOk(), qPrintable(bank1_rip_result.isOk() ? QString() : bank1_rip_result.errorMessage()));
        QCOMPARE(reused_state.getCharsetBuffer()[0], static_cast<uint8_t>(0x55U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND), static_cast<uint8_t>(9U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR1), static_cast<uint8_t>(8U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR2), static_cast<uint8_t>(7U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND3), static_cast<uint8_t>(6U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_FOREGROUND), static_cast<uint8_t>(14U));

        // Re-rip onto the SAME State with ramBank = 0 and empty overrides: PEN_FOREGROUND MUST reset.
        bank1_config.ramBank = 0;
        const vchar64::Result<vchar64::ImportReport> bank0_rip_result = vchar64::vice::RipFromViceSnapshot(
            reused_state, *rip_snapshot_result.value(), bank1_config, vchar64::vice::VicePaletteOverrides { });
        QVERIFY2(bank0_rip_result.isOk(), qPrintable(bank0_rip_result.isOk() ? QString() : bank0_rip_result.errorMessage()));
        QCOMPARE(reused_state.getCharsetBuffer()[0], static_cast<uint8_t>(0xAAU));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND), static_cast<uint8_t>(2U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR1), static_cast<uint8_t>(3U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR2), static_cast<uint8_t>(4U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND3), static_cast<uint8_t>(5U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_FOREGROUND), State::TILE_COLORS_DEFAULT);
    }
}

void TestViceStudio::testViceMapScanCancel()
{
    // Cooperative cancellation in ScanViceMapCandidates().
    const QString rambo_path = SourcePath(QStringLiteral("tests/rambo-hiscores.vsf"));
    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snapshot_result
        = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY(snapshot_result.isOk());
    const uint8_t* const ram = snapshot_result.value()->ramBankData(0);
    const std::vector<std::pair<int, int>> excludes {
        { 0xD000, State::CHAR_BUFFER_SIZE },
        { 0xEF00, 68 * 64 },
    };

    const std::atomic<bool> canceled { true };
    const std::vector<vchar64::ViceMapCandidate> aborted
        = vchar64::ScanViceMapCandidates(ram, 67, excludes, 12, &canceled);
    QVERIFY(aborted.empty());

    const std::atomic<bool> active { false };
    const std::vector<vchar64::ViceMapCandidate> found
        = vchar64::ScanViceMapCandidates(ram, 67, excludes, 12, &active);
    QVERIFY(!found.empty());
}

void TestViceStudio::testViceRipRecipeV1V2SerializationAndAdversarialJson()
{
    // 1. Legacy v1 deserialization (both absent schemaVersion and schemaVersion == 1):
    //    exact fgMode UI index -> State::ForegroundColorMode swap mapping (0 <-> 2).
    static constexpr std::array<std::pair<int, State::ForegroundColorMode>, 4> kForegroundMapping = { {
        { 0, State::FOREGROUND_COLOR_PER_CHAR },
        { 1, State::FOREGROUND_COLOR_PER_TILE },
        { 2, State::FOREGROUND_COLOR_GLOBAL },
        { 3, State::FOREGROUND_COLOR_PER_CHAR_DEF },
    } };
    for (const bool include_v1_tag : { false, true }) {
        for (const auto& [legacy_fg, expected_enum] : kForegroundMapping) {
            QJsonObject recipe_json;
            if (include_v1_tag) {
                recipe_json.insert(QStringLiteral("schemaVersion"), 1);
            }
            recipe_json.insert(QStringLiteral("charsetAddr"), 0x2000);
            recipe_json.insert(QStringLiteral("screenAddr"), 0x0400);
            recipe_json.insert(QStringLiteral("charMode"), 1);
            recipe_json.insert(QStringLiteral("fgMode"), legacy_fg);
            recipe_json.insert(QStringLiteral("pictureRip"), false);

            const vchar64::Result<vchar64::vice::ViceRipRecipe> decoded
                = vchar64::vice::DeserializeViceRipRecipe(recipe_json);
            QVERIFY2(decoded.isOk(), qPrintable(decoded.isOk() ? QString() : decoded.errorMessage()));
            QCOMPARE(decoded.value().config.foregroundColorMode, static_cast<uint8_t>(expected_enum));
            QCOMPARE(decoded.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            QVERIFY(!vchar64::vice::RecipeRequiresUnalignedAddresses(decoded.value().config));
        }
    }

    // Legacy v1 pictureRip + charMode (0=Bitmap Hi-Res, 1=Bitmap MC).
    {
        QJsonObject bitmap_hires_json;
        bitmap_hires_json.insert(QStringLiteral("pictureRip"), true);
        bitmap_hires_json.insert(QStringLiteral("charMode"), 0);
        bitmap_hires_json.insert(QStringLiteral("charsetAddr"), 0x1235);
        bitmap_hires_json.insert(QStringLiteral("screenAddr"), 0x0503);
        const vchar64::Result<vchar64::vice::ViceRipRecipe> hires_result
            = vchar64::vice::DeserializeViceRipRecipe(bitmap_hires_json);
        QVERIFY(hires_result.isOk());
        QCOMPARE(hires_result.value().config.pictureRipMode, true);
        QCOMPARE(hires_result.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES));
        QVERIFY(vchar64::vice::RecipeRequiresUnalignedAddresses(hires_result.value().config));

        QJsonObject bitmap_multicolor_json;
        bitmap_multicolor_json.insert(QStringLiteral("pictureRip"), true);
        bitmap_multicolor_json.insert(QStringLiteral("charMode"), 1);
        const vchar64::Result<vchar64::vice::ViceRipRecipe> multicolor_result
            = vchar64::vice::DeserializeViceRipRecipe(bitmap_multicolor_json);
        QVERIFY(multicolor_result.isOk());
        QCOMPARE(multicolor_result.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
    }

    // 2. Schema v2 serialization emits schemaVersion == 2 + all 11 legacy keys + v2 fields, and round-trips losslessly.
    {
        vchar64::vice::ViceRipRecipe recipe;
        recipe.config.ramBank = 1;
        recipe.config.charsetOrBitmapAddress = 0xD000U;
        recipe.config.screenRamAddress = 0x4000U;
        recipe.config.colorRamAddress = 0x9001;
        recipe.config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        recipe.config.pictureRipMode = false;
        recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        recipe.config.tileTableAddress = 0xEF00U;
        recipe.config.tileSize = QSize(8, 8);
        recipe.config.tileCount = 68;
        recipe.config.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
        recipe.config.tileOrCharColorRamAddress = 0x3800;
        recipe.config.charMaterialsRamAddress = 0x3800;
        recipe.config.charMaterialsHighNibble = true;
        recipe.config.mapRamAddress = 0xE000;
        recipe.config.mapLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
        recipe.config.map16BitLE = false;
        recipe.config.mapSize = QSize(16, 238);
        recipe.config.mapCropRect = QRect(0, 119, 16, 119);
        recipe.paletteOverrides.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 6U };
        recipe.paletteOverrides.globalForeground = 14U;

        const QJsonObject json = vchar64::vice::SerializeViceRipRecipe(recipe);
        QCOMPARE(json.value(QStringLiteral("schemaVersion")).toInt(-1), 2);
        QCOMPARE(json.value(QStringLiteral("fgMode")).toInt(-1), 2); // GLOBAL -> legacy UI index 2.
        QCOMPARE(json.value(QStringLiteral("ramBank")).toInt(-1), 1);

        static constexpr std::array<const char*, 11> kLegacyKeys = {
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
            QVERIFY2(json.contains(QLatin1String(key)), key);
        }

        const QByteArray encoded = vchar64::vice::SerializeViceRipRecipeJson(recipe, /*compact=*/false);
        const vchar64::Result<vchar64::vice::ViceRipRecipe> decoded
            = vchar64::vice::DeserializeViceRipRecipeJson(encoded);
        QVERIFY2(decoded.isOk(), qPrintable(decoded.isOk() ? QString() : decoded.errorMessage()));
        QCOMPARE(decoded.value(), recipe);
    }

    // Round-trip ECM and Bitmap Hi-Res / Multicolor modes.
    for (const State::CharacterMode mode : {
             State::CHARACTER_MODE_HIRES,
             State::CHARACTER_MODE_MULTICOLOR,
             State::CHARACTER_MODE_EXTENDED_COLOR,
             State::CHARACTER_MODE_BITMAP_HIRES,
             State::CHARACTER_MODE_BITMAP_MULTICOLOR }) {
        vchar64::vice::ViceRipRecipe recipe;
        recipe.config.pictureRipMode = State::isBitmapMode(mode);
        recipe.config.characterMode = static_cast<uint8_t>(mode);
        recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);

        const vchar64::Result<vchar64::vice::ViceRipRecipe> round_trip
            = vchar64::vice::DeserializeViceRipRecipe(vchar64::vice::SerializeViceRipRecipe(recipe));
        QVERIFY(round_trip.isOk());
        QCOMPARE(round_trip.value(), recipe);
    }

    // 3. Adversarial JSON handling: empty object, malformed JSON, out-of-range values, bad schemaVersion.
    {
        const vchar64::Result<vchar64::vice::ViceRipRecipe> empty_result
            = vchar64::vice::DeserializeViceRipRecipe(QJsonObject { });
        QVERIFY(empty_result.isOk());
        QCOMPARE(empty_result.value().config.ramBank, 0);
        QCOMPARE(empty_result.value().config.charsetOrBitmapAddress, static_cast<uint16_t>(0x2000U));

        const vchar64::Result<vchar64::vice::ViceRipRecipe> bad_json
            = vchar64::vice::DeserializeViceRipRecipeJson(QByteArrayLiteral("{broken json"));
        QVERIFY(!bad_json.isOk());
        QCOMPARE(bad_json.error().code, vchar64::ErrorCode::UnsupportedFormat);

        const vchar64::Result<vchar64::vice::ViceRipRecipe> array_json
            = vchar64::vice::DeserializeViceRipRecipeJson(QByteArrayLiteral("[1, 2, 3]"));
        QVERIFY(!array_json.isOk());
        QCOMPARE(array_json.error().code, vchar64::ErrorCode::UnsupportedFormat);
        QVERIFY(array_json.errorMessage().contains(QStringLiteral("root must be an object")));
        QVERIFY(!array_json.errorMessage().contains(QStringLiteral("no error"), Qt::CaseInsensitive));

        QJsonObject bad_version_json;
        bad_version_json.insert(QStringLiteral("schemaVersion"), 99);
        const vchar64::Result<vchar64::vice::ViceRipRecipe> bad_version_result
            = vchar64::vice::DeserializeViceRipRecipe(bad_version_json);
        QVERIFY(!bad_version_result.isOk());
        QCOMPARE(bad_version_result.error().code, vchar64::ErrorCode::UnsupportedVersion);

        QJsonObject clamped_json;
        clamped_json.insert(QStringLiteral("schemaVersion"), 2);
        clamped_json.insert(QStringLiteral("charsetAddr"), -5);
        clamped_json.insert(QStringLiteral("screenAddr"), 0x20000);
        clamped_json.insert(QStringLiteral("tileW"), 0);
        clamped_json.insert(QStringLiteral("tileH"), 99);
        clamped_json.insert(QStringLiteral("ramBank"), 99);
        QJsonObject bad_crop;
        bad_crop.insert(QStringLiteral("x"), 0);
        bad_crop.insert(QStringLiteral("y"), 0);
        bad_crop.insert(QStringLiteral("w"), 0);
        bad_crop.insert(QStringLiteral("h"), -4);
        clamped_json.insert(QStringLiteral("mapCropRect"), bad_crop);
        QJsonObject bad_palette_json;
        bad_palette_json.insert(QStringLiteral("d021"), 255);
        bad_palette_json.insert(QStringLiteral("d022"), -10);
        bad_palette_json.insert(QStringLiteral("d025"), 999);
        bad_palette_json.insert(QStringLiteral("globalFg"), 255);
        clamped_json.insert(QStringLiteral("paletteOverrides"), bad_palette_json);

        const vchar64::Result<vchar64::vice::ViceRipRecipe> clamped_result
            = vchar64::vice::DeserializeViceRipRecipe(clamped_json);
        QVERIFY(clamped_result.isOk());
        const vchar64::vice::ViceRipRecipe& clamped_recipe = clamped_result.value();
        QCOMPARE(clamped_recipe.config.charsetOrBitmapAddress, static_cast<uint16_t>(0x0000U));
        QCOMPARE(clamped_recipe.config.screenRamAddress, static_cast<uint16_t>(0xFFFFU));
        QCOMPARE(clamped_recipe.config.tileSize.width(), 1);
        QCOMPARE(clamped_recipe.config.tileSize.height(), State::MAX_TILE_HEIGHT);
        QCOMPARE(clamped_recipe.config.ramBank, vchar64::vice::kMaxC128RamBanks - 1);
        QVERIFY(!clamped_recipe.config.mapCropRect.has_value());
        QVERIFY(clamped_recipe.paletteOverrides.vicBgColors.has_value());
        QCOMPARE((*clamped_recipe.paletteOverrides.vicBgColors)[0], static_cast<uint8_t>(15U));
        QCOMPARE((*clamped_recipe.paletteOverrides.vicBgColors)[1], static_cast<uint8_t>(0U));
        QVERIFY(clamped_recipe.paletteOverrides.globalForeground.has_value());
        QCOMPARE(*clamped_recipe.paletteOverrides.globalForeground, static_cast<uint8_t>(15U));

        QJsonObject negative_bank_json;
        negative_bank_json.insert(QStringLiteral("ramBank"), -1);
        const vchar64::Result<vchar64::vice::ViceRipRecipe> negative_bank_result
            = vchar64::vice::DeserializeViceRipRecipe(negative_bank_json);
        QVERIFY(negative_bank_result.isOk());
        QCOMPARE(negative_bank_result.value().config.ramBank, 0);
    }
}

void TestViceStudio::testViceMemoryAnalyzerSevenSnapshotAccuracyMatrix()
{
    using vchar64::vice::CharsetDiscovery;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::MemoryRegionKind;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::VicRegisterCluster;

    auto find_charset = [](const ViceAnalysisResult& analysis, uint16_t address) -> const CharsetDiscovery* {
        for (const CharsetDiscovery& item : analysis.charsets) {
            if (item.address == address) {
                return &item;
            }
        }
        return nullptr;
    };

    auto find_cluster = [](const ViceAnalysisResult& analysis, uint16_t code_address) -> const VicRegisterCluster* {
        for (const VicRegisterCluster& item : analysis.vicClusters) {
            if (item.codeAddress == code_address) {
                return &item;
            }
        }
        return nullptr;
    };

    auto find_map = [](const std::vector<MapDiscovery>& maps, uint16_t address, int width, int height)
        -> const MapDiscovery* {
        for (const MapDiscovery& item : maps) {
            if (item.address == address && item.width == width && item.height == height) {
                return &item;
            }
        }
        return nullptr;
    };

    // 1. bluemax.vsf (C64, Active $2000 MC).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/bluemax.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x2000U });
        QCOMPARE(analysis.activeVic.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x2000U });
        QVERIFY(analysis.charsets[0].isActiveVic);
        QVERIFY(find_charset(analysis, 0x3000U) != nullptr);

        // Sprite-only $D025/$D026 cluster at $482C is no longer tracked.
        QCOMPARE(find_cluster(analysis, 0x482CU), nullptr);

        const VicRegisterCluster* const vic_cluster = find_cluster(analysis, 0x7109U);
        QVERIFY(vic_cluster != nullptr);
        QCOMPARE(vic_cluster->d018, std::optional<uint8_t> { 0x1CU });

        QCOMPARE(analysis.pageMap[0x20], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[analysis.activeVic.screenRamAddress / 256U], MemoryRegionKind::kScreenRam);
    }

    // 2. boulder_dash-cave1.vsf (C64, Active $3000 MC pinned #1, 0 6502 clusters).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/boulder_dash-cave1.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x3000U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x3000U });
        QVERIFY(analysis.charsets[0].isActiveVic);
        QVERIFY(find_charset(analysis, 0x2000U) != nullptr);

        QVERIFY(analysis.vicClusters.empty());
        QCOMPARE(analysis.pageMap[0x30], MemoryRegionKind::kCharset);
    }

    // 3. rambo-hiscores.vsf (C64, Active $7800 ECM, hidden $D000 MC charset, $1C90/$1C50 6502, Pass A & B maps).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-hiscores.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x7800U });
        QCOMPARE(analysis.activeVic.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));

        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x7800U });
        QVERIFY(analysis.charsets[0].isActiveVic);

        const CharsetDiscovery* const charset_d000 = find_charset(analysis, 0xD000U);
        QVERIFY(charset_d000 != nullptr);
        QVERIFY(charset_d000->multicolorHint);

        // Must reject $E000/$E800 world map and $F000/$F800 tile table slots as charsets.
        QCOMPARE(find_charset(analysis, 0xE000U), nullptr);
        QCOMPARE(find_charset(analysis, 0xE800U), nullptr);
        QCOMPARE(find_charset(analysis, 0xF000U), nullptr);
        QCOMPARE(find_charset(analysis, 0xF800U), nullptr);

        const VicRegisterCluster* const palette_cluster = find_cluster(analysis, 0x1C90U);
        QVERIFY(palette_cluster != nullptr);
        QCOMPARE(palette_cluster->d021, std::optional<uint8_t> { 11U });
        QCOMPARE(palette_cluster->d022, std::optional<uint8_t> { 0U });
        QCOMPARE(palette_cluster->d023, std::optional<uint8_t> { 8U });
        QCOMPARE(palette_cluster->registerCount(), 3);

        const VicRegisterCluster* const bank_cluster = find_cluster(analysis, 0x1C50U);
        QVERIFY(bank_cluster != nullptr);
        QVERIFY(bank_cluster->d018.has_value());
        QVERIFY(bank_cluster->dd00.has_value());

        // Pass A multi-threshold (<= 63 and <= 79) isolates BOTH $E770 (16x119) and $E000 (16x238).
        QVERIFY(find_map(analysis.mapDiscoveries, 0xE770U, 16, 119) != nullptr);
        QVERIFY(find_map(analysis.mapDiscoveries, 0xE000U, 16, 238) != nullptr);

        // Pass B (maxTileIndex = 67, excluding $D000 charset & $EF00..$FFFF tile table):
        // verify exact visual crop mapping for kRowMajor vs kRowMajorFlipY.
        const std::vector<std::pair<int, int>> pass_b_excludes {
            { 0xD000, State::CHAR_BUFFER_SIZE },
            { 0xEF00, 68 * 64 },
        };
        const ViceMapScanResult pass_b_row_major = vchar64::vice::ScanViceMapDiscoveries(
            *loaded.value(),
            0,
            67,
            ViceMapLayout::kRowMajor,
            pass_b_excludes);
        QVERIFY(!pass_b_row_major.wasCanceled);
        const MapDiscovery* const row_major_map = find_map(pass_b_row_major.mapDiscoveries, 0xE000U, 16, 238);
        QVERIFY(row_major_map != nullptr);
        QVERIFY(row_major_map->isDuplicateHalf);
        QCOMPARE(row_major_map->dominantTile, uint8_t { 0x02U });
        QVERIFY(row_major_map->nonDominantPairs >= 32);
        QVERIFY(row_major_map->nonDominantMatch >= 0.85);
        QCOMPARE(row_major_map->suggestedUniqueCrop, std::optional<QRect> { QRect(0, 0, 16, 119) });

        const ViceMapScanResult pass_b_flip_y = vchar64::vice::ScanViceMapDiscoveries(
            *loaded.value(),
            0,
            67,
            ViceMapLayout::kRowMajorFlipY,
            pass_b_excludes);
        QVERIFY(!pass_b_flip_y.wasCanceled);
        const MapDiscovery* const flip_y_map = find_map(pass_b_flip_y.mapDiscoveries, 0xE000U, 16, 238);
        QVERIFY(flip_y_map != nullptr);
        QVERIFY(flip_y_map->isDuplicateHalf);
        QVERIFY(flip_y_map->nonDominantMatch >= 0.85);
        QCOMPARE(flip_y_map->suggestedUniqueCrop, std::optional<QRect> { QRect(0, 119, 16, 119) });

        // Empirically verify that QRect(0, 119, 16, 119) under kRowMajorFlipY isolates
        // RAM half 0 ($E000..$E76F), whose bottom visual row (y = 237 -> cropped y = 118)
        // corresponds directly to RAM row 0 ($E000..$E00F).
        vchar64::vice::ViceRipSession flip_y_session;
        flip_y_session.setSnapshot(loaded.value());
        vchar64::vice::ViceRipConfig rambo_config;
        rambo_config.charsetOrBitmapAddress = 0xD000U;
        rambo_config.screenRamAddress = analysis.activeVic.screenRamAddress;
        rambo_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        rambo_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        rambo_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        rambo_config.tileTableAddress = 0xEF00U;
        rambo_config.tileSize = QSize(8, 8);
        rambo_config.tileCount = 68;
        rambo_config.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
        rambo_config.mapRamAddress = 0xE000;
        rambo_config.mapSize = QSize(16, 238);
        rambo_config.mapLayout = ViceMapLayout::kRowMajorFlipY;
        rambo_config.mapCropRect = flip_y_map->suggestedUniqueCrop;
        flip_y_session.setConfig(rambo_config);
        static_cast<void>(flip_y_session.syncDirtyStages());

        vchar64::ViceMergeSelection full_selection;
        full_selection.importCharset = true;
        full_selection.importTileset = true;
        full_selection.importMap = true;
        const vchar64::Result<std::unique_ptr<State>> cropped_result
            = flip_y_session.buildFinalizedNewProjectState(full_selection);
        QVERIFY(cropped_result.isOk());
        QCOMPARE(cropped_result.value()->getMapSize(), QSize(16, 119));
        const uint8_t* const rambo_ram = loaded.value()->ramBankData(0);
        for (int x = 0; x < 16; ++x) {
            QCOMPARE(cropped_result.value()->getTileIndexFromMap(QPoint(x, 118)), static_cast<int>(rambo_ram[0xE000 + x]));
            QCOMPARE(cropped_result.value()->getTileIndexFromMap(QPoint(x, 0)), static_cast<int>(rambo_ram[0xE760 + x]));
        }

        QCOMPARE(analysis.pageMap[0x78], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[0xD0], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[0xE0], MemoryRegionKind::kMapData);
    }

    // 4. Synthetic SEUCK snapshot (C64, Active $F800 SEUCK).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded = MakeSyntheticSeuckSnapshot();
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QVERIFY(analysis.activeVic.isSeuck);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0xF800U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0xF800U });

        const VicRegisterCluster* const cluster = find_cluster(analysis, 0x61A2U);
        QVERIFY(cluster != nullptr);
        QCOMPARE(cluster->d018, std::optional<uint8_t> { 0xBCU });
        QCOMPARE(cluster->d021, std::optional<uint8_t> { 6U });
        QCOMPARE(analysis.pageMap[0xF8], MemoryRegionKind::kCharset);
    }

    // 5. super-mario-vice3.6.vsf (C64, Active $F800 MC, $C800 sprites rejected, $0000 ZP rejected).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/super-mario-vice3.6.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0xF800U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0xF800U });
        QCOMPARE(find_charset(analysis, 0x0000U), nullptr);
        QCOMPARE(find_charset(analysis, 0xC800U), nullptr);
        QCOMPARE(analysis.pageMap[0xC8], MemoryRegionKind::kSpriteData);

        QVERIFY(analysis.vicClusters.empty());
        QCOMPARE(analysis.pageMap[0xF8], MemoryRegionKind::kCharset);
    }

    // 6. the_race_128_vice3.vsf (C128, Active $3800 HR Bank 0 + Bank 1 analysis).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult bank0 = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!bank0.wasCanceled);
        QCOMPARE(bank0.ramBank, 0);
        QCOMPARE(bank0.activeVic.charsetAddress, uint16_t { 0x3800U });
        QVERIFY(!bank0.charsets.empty());
        QCOMPARE(bank0.charsets[0].address, uint16_t { 0x3800U });

        // Sprite-only $D025/$D026 cluster at $2311 is no longer tracked; $2BED ($D018+$D021) remains.
        QCOMPARE(find_cluster(bank0, 0x2311U), nullptr);

        const VicRegisterCluster* const vic_cluster = find_cluster(bank0, 0x2BEDU);
        QVERIFY(vic_cluster != nullptr);
        QCOMPARE(vic_cluster->d018, std::optional<uint8_t> { 0x1EU });
        QCOMPARE(vic_cluster->d021, std::optional<uint8_t> { 2U });
        QCOMPARE(bank0.pageMap[0x38], MemoryRegionKind::kCharset);

        // Bank 1 analysis runs cleanly without crashing and classifies non-empty pages.
        const ViceAnalysisResult bank1_analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 1);
        QVERIFY(!bank1_analysis.wasCanceled);
        QCOMPARE(bank1_analysis.ramBank, 1);
        int non_empty_bank1_pages = 0;
        for (const MemoryRegionKind kind : bank1_analysis.pageMap) {
            if (kind != MemoryRegionKind::kEmpty) {
                ++non_empty_bank1_pages;
            }
        }
        QVERIFY(non_empty_bank1_pages > 0);
    }

    // 7. world_cup_carnival.vsf (C64, Active $3000 MC).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/world_cup_carnival.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x3000U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x3000U });
        QVERIFY(find_charset(analysis, 0x3800U) != nullptr);

        const VicRegisterCluster* const palette_cluster = find_cluster(analysis, 0x462FU);
        QVERIFY(palette_cluster != nullptr);
        QCOMPARE(palette_cluster->d021, std::optional<uint8_t> { 5U });
        QCOMPARE(palette_cluster->d022, std::optional<uint8_t> { 9U });
        QCOMPARE(palette_cluster->d023, std::optional<uint8_t> { 1U });

        // Sprite-only $D025/$D026 cluster at $4C1B is no longer tracked.
        QCOMPARE(find_cluster(analysis, 0x4C1BU), nullptr);
        QCOMPARE(analysis.pageMap[0x30], MemoryRegionKind::kCharset);
    }
}

void TestViceStudio::testViceMemoryAnalyzerAdversarialAndCancellation()
{
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::VicRegisterCluster;

    auto make_synthetic_snapshot = [](const std::array<uint8_t, 65536>& ram) -> std::shared_ptr<const ViceSnapshot> {
        std::vector<std::array<uint8_t, 65536>> banks { ram };
        std::array<uint8_t, 1024> color_ram { };
        std::array<uint8_t, 64> vic_registers { };
        vic_registers[0x11U] = 0x1BU;
        vic_registers[0x16U] = 0x08U;
        vic_registers[0x18U] = 0x14U;
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> created = ViceSnapshot::fromRawMemory(
            std::move(banks),
            color_ram,
            vic_registers,
            0x03U,
            false,
            QStringLiteral("SyntheticAdversarial"));
        return created.isOk() ? created.value() : nullptr;
    };

    // 1. 6502 bounds safety at $FFFD-$FFFF (pc + 2 >= 65536 must never OOB read).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        (*ram)[0xFFFDU] = 0xA9U;
        (*ram)[0xFFFEU] = 0x05U;
        (*ram)[0xFFFFU] = 0x8DU;
        const std::shared_ptr<const ViceSnapshot> snapshot1 = make_synthetic_snapshot(*ram);
        QVERIFY(snapshot1 != nullptr);
        const ViceAnalysisResult analysis1 = vchar64::vice::AnalyzeViceSnapshot(*snapshot1, 0);
        QVERIFY(analysis1.vicClusters.empty());

        ram->fill(0U);
        (*ram)[0xFFFCU] = 0xA9U;
        (*ram)[0xFFFDU] = 0x05U;
        (*ram)[0xFFFEU] = 0x8DU;
        (*ram)[0xFFFFU] = 0x21U;
        const std::shared_ptr<const ViceSnapshot> snapshot2 = make_synthetic_snapshot(*ram);
        QVERIFY(snapshot2 != nullptr);
        const ViceAnalysisResult analysis2 = vchar64::vice::AnalyzeViceSnapshot(*snapshot2, 0);
        QVERIFY(analysis2.vicClusters.empty());
    }

    // 2. 6502 register clobber, control-flow invalidation, independent register tracking, & $DD00 filtering.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);

        auto write_bytes = [&](size_t address, std::initializer_list<uint8_t> bytes) {
            size_t cursor = address;
            for (const uint8_t value : bytes) {
                (*ram)[cursor++] = value;
            }
        };

        // Block A ($1000): LDA #$05; RTS; STA $D021 + valid nearby $D022/$D023 -> $D021 must NOT be recorded.
        write_bytes(0x1000U, { 0xA9U, 0x05U, 0x60U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x03U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x04U, 0x8DU, 0x23U, 0xD0U });
        // Block B ($1100): LDA #$05; JSR $1000; STA $D021 -> must NOT record $D021.
        write_bytes(0x1100U, { 0xA9U, 0x05U, 0x20U, 0x00U, 0x10U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x06U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x07U, 0x8DU, 0x23U, 0xD0U });
        // Block C ($1200): LDA #$05; JMP $2000; STA $D021 -> must NOT record $D021.
        write_bytes(0x1200U, { 0xA9U, 0x05U, 0x4CU, 0x00U, 0x20U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x08U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x09U, 0x8DU, 0x23U, 0xD0U });
        // Block D ($1300): LDA #$05; LDA ($FB),Y; STA $D021 -> must NOT record $D021.
        write_bytes(0x1300U, { 0xA9U, 0x05U, 0xB1U, 0xFBU, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x0AU, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x0BU, 0x8DU, 0x23U, 0xD0U });
        // Block E ($1400): LDA #$05; LDX #$02; STA $D021; STX $D022 -> MUST record BOTH $D021=5 and $D022=2.
        write_bytes(0x1400U, { 0xA9U, 0x05U, 0xA2U, 0x02U, 0x8DU, 0x21U, 0xD0U, 0x8EU, 0x22U, 0xD0U });
        // Block F ($1500): Standalone LDA #$03; STA $DD00; LDA #$02; STA $DD00 -> MUST be rejected (Kernal/IEC noise).
        write_bytes(0x1500U, { 0xA9U, 0x03U, 0x8DU, 0x00U, 0xDDU, 0xA9U, 0x02U, 0x8DU, 0x00U, 0xDDU });

        const std::shared_ptr<const ViceSnapshot> snapshot = make_synthetic_snapshot(*ram);
        QVERIFY(snapshot != nullptr);
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*snapshot, 0);

        bool found_independent_pair = false;
        for (const VicRegisterCluster& cluster : analysis.vicClusters) {
            // Blocks A..D ($1000..$13FF): must never have $D021 recorded.
            if (cluster.codeAddress >= 0x1000U && cluster.codeAddress < 0x1400U) {
                QVERIFY2(
                    !cluster.d021.has_value(),
                    qPrintable(QStringLiteral("Unexpected $D021 at $%1").arg(cluster.codeAddress, 4, 16, QLatin1Char('0'))));
            }
            // Block E ($1404): exact independent register pair $D021=5 and $D022=2.
            if (cluster.codeAddress == 0x1404U) {
                QCOMPARE(cluster.d021, std::optional<uint8_t> { 5U });
                QCOMPARE(cluster.d022, std::optional<uint8_t> { 2U });
                found_independent_pair = true;
            }
            // Block F ($1500..$15FF): standalone $DD00-only cluster must be absent.
            QVERIFY(cluster.codeAddress < 0x1500U || cluster.codeAddress >= 0x1600U);
        }
        QVERIFY(found_independent_pair);
    }

    // 3. Sparse map duplicate-half rejection (< 32 non-dominant pairs) vs positive >= 32 contrast.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0xFFU); // High sentinel byte isolates our synthetic map cleanly.

        // Construct a 16x64 map at $6000 where ~95% of cells are dominant tile $01
        // and only 25 matching non-dominant pairs (< 32) exist across the two 16x32 halves.
        const size_t map_base = 0x6000U;
        std::fill_n(ram->data() + map_base, 16U * 64U, uint8_t { 0x01U });
        for (int i = 0; i < 25; ++i) {
            const uint8_t tile = static_cast<uint8_t>(2 + (i % 4));
            const size_t offset = static_cast<size_t>(i * 16 + (i % 16));
            (*ram)[map_base + offset] = tile;
            (*ram)[map_base + 16U * 32U + offset] = tile;
        }

        const std::shared_ptr<const ViceSnapshot> snapshot = make_synthetic_snapshot(*ram);
        QVERIFY(snapshot != nullptr);
        const ViceMapScanResult scan = vchar64::vice::ScanViceMapDiscoveries(
            *snapshot,
            0,
            15,
            ViceMapLayout::kRowMajor);
        QVERIFY(!scan.wasCanceled);
        QVERIFY(!scan.mapDiscoveries.empty());
        bool found_sparse_6000 = false;
        for (const MapDiscovery& discovery : scan.mapDiscoveries) {
            if (discovery.address == 0x6000U && discovery.width == 16 && discovery.height == 64) {
                found_sparse_6000 = true;
                QVERIFY(!discovery.isDuplicateHalf);
                QVERIFY(!discovery.suggestedUniqueCrop.has_value());
                QCOMPARE(discovery.nonDominantPairs, 25);
            }
        }
        QVERIFY(found_sparse_6000);

        // Positive contrast: add 10 more matching non-dominant pairs -> 35 >= 32 ->
        // detected as duplicate half with exact visual crop for kRowMajor vs kRowMajorFlipY.
        for (int i = 25; i < 35; ++i) {
            const uint8_t tile = static_cast<uint8_t>(2 + (i % 4));
            const size_t offset = static_cast<size_t>((i % 32) * 16 + ((i + 5) % 16));
            (*ram)[map_base + offset] = tile;
            (*ram)[map_base + 16U * 32U + offset] = tile;
        }
        const std::shared_ptr<const ViceSnapshot> duplicate_snapshot = make_synthetic_snapshot(*ram);
        QVERIFY(duplicate_snapshot != nullptr);

        const ViceMapScanResult row_major_scan = vchar64::vice::ScanViceMapDiscoveries(
            *duplicate_snapshot,
            0,
            15,
            ViceMapLayout::kRowMajor);
        bool found_dup_row_major = false;
        for (const MapDiscovery& discovery : row_major_scan.mapDiscoveries) {
            if (discovery.address == 0x6000U && discovery.width == 16 && discovery.height == 64) {
                found_dup_row_major = true;
                QVERIFY(discovery.isDuplicateHalf);
                QCOMPARE(discovery.nonDominantPairs, 35);
                QCOMPARE(discovery.nonDominantMatch, 1.0);
                QCOMPARE(discovery.suggestedUniqueCrop, std::optional<QRect> { QRect(0, 0, 16, 32) });
            }
        }
        QVERIFY(found_dup_row_major);

        const ViceMapScanResult flip_y_scan = vchar64::vice::ScanViceMapDiscoveries(
            *duplicate_snapshot,
            0,
            15,
            ViceMapLayout::kRowMajorFlipY);
        bool found_dup_flip_y = false;
        for (const MapDiscovery& discovery : flip_y_scan.mapDiscoveries) {
            if (discovery.address == 0x6000U && discovery.width == 16 && discovery.height == 64) {
                found_dup_flip_y = true;
                QVERIFY(discovery.isDuplicateHalf);
                QCOMPARE(discovery.nonDominantPairs, 35);
                QCOMPARE(discovery.suggestedUniqueCrop, std::optional<QRect> { QRect(0, 32, 16, 32) });
            }
        }
        QVERIFY(found_dup_flip_y);
    }

    // 4. Cooperative cancellation across AnalyzeViceSnapshot(), ScanViceMapDiscoveries(), and ScanViceMapCandidates().
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-hiscores.vsf")));
        QVERIFY(loaded.isOk());

        const std::atomic<bool> cancel_true { true };
        const ViceAnalysisResult canceled_a = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0, &cancel_true);
        QVERIFY(canceled_a.wasCanceled);

        const ViceMapScanResult canceled_b = vchar64::vice::ScanViceMapDiscoveries(
            *loaded.value(),
            0,
            67,
            ViceMapLayout::kRowMajorFlipY,
            { },
            &cancel_true);
        QVERIFY(canceled_b.wasCanceled);
        QVERIFY(canceled_b.mapDiscoveries.empty());

        const std::vector<vchar64::ViceMapCandidate> canceled_raw = vchar64::ScanViceMapCandidates(
            loaded.value()->ramBankData(0),
            67,
            { },
            12,
            &cancel_true);
        QVERIFY(canceled_raw.empty());
    }
}

void TestViceStudio::testViceRipSessionDirtyStagesCacheIsolationAndOracle()
{
    using vchar64::vice::RipDirtyStage;
    using vchar64::vice::StageMask;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::VicePaletteOverrides;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;

    auto assert_states_equivalent = [](const State& actual, const State& expected, const char* label) {
        QVERIFY2(actual.characterMode() == expected.characterMode(), label);
        QVERIFY2(actual.getForegroundColorMode() == expected.getForegroundColorMode(), label);
        QVERIFY2(actual.charset() == expected.charset(), label);
        QVERIFY2(actual.getTileProperties() == expected.getTileProperties(), label);
        QVERIFY2(actual.tileTable() == expected.tileTable(), label);
        QVERIFY2(actual.tileColors() == expected.tileColors(), label);
        QVERIFY2(actual.tileScreenColors() == expected.tileScreenColors(), label);
        QVERIFY2(actual.charColors() == expected.charColors(), label);
        QVERIFY2(actual.charMaterials() == expected.charMaterials(), label);
        QVERIFY2(actual.getMapSize() == expected.getMapSize(), label);
        QVERIFY2(actual.map() == expected.map(), label);
        QVERIFY2(actual.colorMap() == expected.colorMap(), label);
        QVERIFY2(actual.screenColorMaps() == expected.screenColorMaps(), label);
        for (int pen = 0; pen < State::PEN_MAX; ++pen) {
            QVERIFY2(actual.getGlobalColorForPen(pen) == expected.getGlobalColorForPen(pen), label);
        }
    };

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> rambo_result
        = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-hiscores.vsf")));
    QVERIFY(rambo_result.isOk());
    const std::shared_ptr<const ViceSnapshot> rambo_snapshot = rambo_result.value();

    // 1. Zero-tile-rasterization map scrub (lastSyncedTileCount() == 0).
    ViceRipSession session;
    session.setSnapshot(rambo_snapshot);

    ViceRipConfig config;
    config.charsetOrBitmapAddress = 0xD000U;
    config.screenRamAddress = rambo_snapshot->info().detectedScreenRamAddress;
    config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    config.tileTableAddress = 0xEF00U;
    config.tileSize = QSize(8, 8);
    config.tileCount = 68;
    config.tileLayout = ViceTileLayout::kInterleavedRowMajorFlipY;
    config.mapRamAddress = 0xE000;
    config.mapSize = QSize(16, 238);
    config.mapLayout = ViceMapLayout::kRowMajor;
    session.setConfig(config);

    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kAll));
    QVERIFY(session.previewState() != nullptr);
    QCOMPARE(session.previewState()->undoStack()->count(), 0);

    // Warm TileAtlasCache once.
    session.tileAtlasCache().sync(*session.previewState());
    QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

    // Mutate mapRamAddress ($E000 -> $E100), mapLayout (kRowMajor -> kRowMajorFlipY),
    // and map16BitLE (false -> true -> false): ONLY kMap executes, 0 tiles rasterized.
    config.mapRamAddress = 0xE100;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    config.mapLayout = ViceMapLayout::kRowMajorFlipY;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    config.map16BitLE = true;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    config.map16BitLE = false;
    config.mapRamAddress = 0xE000;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // Mutate mapSize (16x238 -> 16x119): kMap only, still 0 tiles rasterized.
    config.mapSize = QSize(16, 119);
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // 2. mapCropRect zero-rip invariant (set, resize, clear).
    config.mapCropRect = QRect(1, 2, 10, 20);
    session.setConfig(config);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    config.mapCropRect = QRect(2, 3, 8, 12);
    session.setConfig(config);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));

    config.mapCropRect.reset();
    session.setConfig(config);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // 3. Materials-only cache isolation (lastSyncedTileCount() == 0).
    config.charMaterialsRamAddress = 0x3800;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMaterials));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    config.charMaterialsHighNibble = true;
    session.setConfig(config);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMaterials));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    VicePaletteOverrides palette_overrides;

    // 4. Mandatory markAllDirty() invalidation on in-place edits (TileAtlasCache landmine).
    {
        const QImage atlas_before_charset = session.tileAtlasCache().atlasImage().copy();
        config.charsetOrBitmapAddress = 0x7800U;
        session.setConfig(config);
        const uint32_t charset_stages = session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(charset_stages, RipDirtyStage::kCharset));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        QVERIFY(session.tileAtlasCache().atlasImage() != atlas_before_charset);

        // Restore $D000 and scrub tileTableAddress ($EF00 -> $EE00) keeping tileSize & tileCount identical.
        config.charsetOrBitmapAddress = 0xD000U;
        session.setConfig(config);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());
        const QImage atlas_before_tileset = session.tileAtlasCache().atlasImage().copy();
        const uint64_t revision_before = session.previewState()->tileTableRevision();

        config.tileTableAddress = 0xEE00U;
        session.setConfig(config);
        const uint32_t tileset_stages = session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(tileset_stages, RipDirtyStage::kTileset));
        QVERIFY(session.previewState()->tileTableRevision() > revision_before);
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        QVERIFY(session.tileAtlasCache().atlasImage() != atlas_before_tileset);

        // Restore $EF00; mutate vicBgColors, globalForeground, foregroundColorMode -> kPalette + cache invalidated.
        config.tileTableAddress = 0xEF00U;
        session.setConfig(config);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());

        palette_overrides.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 6U };
        session.setPaletteOverrides(palette_overrides);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        // Custom colorRamAddress in Text mode marks kMap | kPalette and invalidates atlas.
        config.colorRamAddress = 0xD800;
        session.setConfig(config);
        QCOMPARE(
            session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        config.colorRamAddress = -1;
        session.setConfig(config);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());

        palette_overrides.globalForeground = 14U;
        session.setPaletteOverrides(palette_overrides);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        // PER_TILE with tileOrCharColorRamAddress < 0: changing mapRamAddress runs kMap | kPalette and invalidates atlas.
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        config.tileOrCharColorRamAddress = -1;
        session.setConfig(config);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());

        config.mapRamAddress = 0xE200;
        session.setConfig(config);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        ViceRipSession cold_per_tile;
        cold_per_tile.setSnapshot(rambo_snapshot);
        cold_per_tile.setPaletteOverrides(palette_overrides);
        cold_per_tile.setConfig(config);
        static_cast<void>(cold_per_tile.syncDirtyStages());
        assert_states_equivalent(*session.previewState(), *cold_per_tile.previewState(), "PER_TILE guessed map scrub");
    }

    // 5. Stale _charColors & _tileColors regression (tileOrCharColorRamAddress: 0xD800 -> -1).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        for (int i = 0; i < 256; ++i) {
            (*ram)[static_cast<size_t>(0xD800 + i)] = static_cast<uint8_t>((i + 5) & 0x0F);
        }
        // Screen cells at $0400 with distinct tile indices & hardware Color RAM values.
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x03U);
        (*ram)[0x0400] = 0x01U;
        color_ram[0] = 0x0AU;
        (*ram)[0x0401] = 0x02U;
        color_ram[1] = 0x0CU;
        std::array<uint8_t, 64> vic_registers { };
        vic_registers[0x11] = 0x1BU;
        vic_registers[0x16] = 0x08U;
        vic_registers[0x18] = 0x14U;

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::fromRawMemory({ *ram }, color_ram, vic_registers, 0x03U, false, QStringLiteral("StaleColors"));
        QVERIFY(snapshot_result.isOk());

        // 5a. FOREGROUND_COLOR_PER_CHAR_DEF: 0xD800 -> -1 must clear stale _charColors.
        ViceRipSession char_session;
        char_session.setSnapshot(snapshot_result.value());
        ViceRipConfig color_config;
        color_config.screenRamAddress = 0x0400U;
        color_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        color_config.tileOrCharColorRamAddress = 0xD800;
        char_session.setConfig(color_config);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->charColors()[0], uint8_t { 5U });

        color_config.tileOrCharColorRamAddress = -1;
        char_session.setConfig(color_config);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->charColors()[0], State::TILE_COLORS_DEFAULT);

        ViceRipSession cold_char;
        cold_char.setSnapshot(snapshot_result.value());
        cold_char.setConfig(color_config);
        static_cast<void>(cold_char.syncDirtyStages());
        assert_states_equivalent(*char_session.previewState(), *cold_char.previewState(), "PER_CHAR_DEF clear");

        // 5b. FOREGROUND_COLOR_PER_TILE: 0xD800 -> -1 must reset _tileColors before reverse-scanning map + colorMap.
        color_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        color_config.tileOrCharColorRamAddress = 0xD800;
        char_session.setConfig(color_config);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->tileColors()[50], uint8_t { (50 + 5) & 0x0F });

        color_config.tileOrCharColorRamAddress = -1;
        char_session.setConfig(color_config);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->tileColors()[1], uint8_t { 0x0AU });
        QCOMPARE(char_session.previewState()->tileColors()[2], uint8_t { 0x0CU });
        QCOMPARE(char_session.previewState()->tileColors()[50], State::TILE_COLORS_DEFAULT);

        ViceRipSession cold_tile;
        cold_tile.setSnapshot(snapshot_result.value());
        cold_tile.setConfig(color_config);
        static_cast<void>(cold_tile.syncDirtyStages());
        assert_states_equivalent(*char_session.previewState(), *cold_tile.previewState(), "PER_TILE clear");
    }

    // 6. Bitmap mode transitions & screenRamAddress.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        for (int i = 0; i < 1000; ++i) {
            (*ram)[static_cast<size_t>(0x0400 + i)] = 0x72U; // Hi-Res fg = 7, bg = 2.
            (*ram)[static_cast<size_t>(0x0800 + i)] = 0xE5U; // Second screen RAM: fg = 14, bg = 5.
            (*ram)[static_cast<size_t>(0x2000 + i * 8)] = static_cast<uint8_t>(i & 0xFF);
        }
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x09U); // Multicolor D800 = 9.
        std::array<uint8_t, 64> vic_registers { };
        vic_registers[0x11] = 0x3BU;
        vic_registers[0x16] = 0x08U;
        vic_registers[0x18] = 0x18U;

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::fromRawMemory({ *ram }, color_ram, vic_registers, 0x03U, false, QStringLiteral("BitmapTransitions"));
        QVERIFY(snapshot_result.isOk());

        ViceRipSession bitmap_session;
        bitmap_session.setSnapshot(snapshot_result.value());
        ViceRipConfig bitmap_config;
        bitmap_config.charsetOrBitmapAddress = 0x2000U;
        bitmap_config.screenRamAddress = 0x0400U;
        bitmap_config.pictureRipMode = false;
        bitmap_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        bitmap_session.setConfig(bitmap_config);
        static_cast<void>(bitmap_session.syncDirtyStages());
        bitmap_session.tileAtlasCache().sync(*bitmap_session.previewState());

        // Text -> Bitmap Hi-Res triggers kAll and invalidates TileAtlasCache.
        bitmap_config.pictureRipMode = true;
        bitmap_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        bitmap_session.setConfig(bitmap_config);
        QCOMPARE(bitmap_session.syncDirtyStages(), StageMask(RipDirtyStage::kAll));
        bitmap_session.tileAtlasCache().sync(*bitmap_session.previewState());
        QVERIFY(bitmap_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bitmap_session.previewState()->tileColors()[0], uint8_t { 7U });
        QCOMPARE(bitmap_session.previewState()->colorMap()[0], uint8_t { 7U });
        QCOMPARE(bitmap_session.previewState()->tileScreenColors()[0], uint8_t { 0x72U });

        // Bitmap Hi-Res -> Bitmap Multicolor switches _tileColors & _colorMaps[0] from (screen>>4) to $D800.
        bitmap_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        bitmap_session.setConfig(bitmap_config);
        const uint32_t bitmap_switch_stages = bitmap_session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(bitmap_switch_stages, RipDirtyStage::kCharset));
        QVERIFY(vchar64::vice::HasDirtyStage(bitmap_switch_stages, RipDirtyStage::kMap));
        QVERIFY(vchar64::vice::HasDirtyStage(bitmap_switch_stages, RipDirtyStage::kPalette));
        bitmap_session.tileAtlasCache().sync(*bitmap_session.previewState());
        QVERIFY(bitmap_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bitmap_session.previewState()->tileColors()[0], uint8_t { 9U });
        QCOMPARE(bitmap_session.previewState()->colorMap()[0], uint8_t { 9U });

        // screenRamAddress change in Bitmap Multicolor runs kMap | kPalette & updates screen colors.
        bitmap_config.screenRamAddress = 0x0800U;
        bitmap_session.setConfig(bitmap_config);
        QCOMPARE(
            bitmap_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        bitmap_session.tileAtlasCache().sync(*bitmap_session.previewState());
        QVERIFY(bitmap_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bitmap_session.previewState()->tileScreenColors()[0], uint8_t { 0xE5U });
        QCOMPARE((*bitmap_session.previewState()->screenColorMapAt(0))[0], uint8_t { 0xE5U });

        // Switch back to Bitmap Hi-Res and scrub screenRamAddress -> updates Hi-Res _tileColors & _colorMaps[0].
        bitmap_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        bitmap_session.setConfig(bitmap_config);
        static_cast<void>(bitmap_session.syncDirtyStages());
        QCOMPARE(bitmap_session.previewState()->tileColors()[0], uint8_t { 0x0EU });
        QCOMPARE(bitmap_session.previewState()->colorMap()[0], uint8_t { 0x0EU });

        bitmap_config.screenRamAddress = 0x0400U;
        bitmap_session.setConfig(bitmap_config);
        QCOMPARE(
            bitmap_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        QCOMPARE(bitmap_session.previewState()->tileColors()[0], uint8_t { 7U });
        QCOMPARE(bitmap_session.previewState()->colorMap()[0], uint8_t { 7U });

        // colorRamAddress change in Bitmap mode marks kCharset | kMap | kPalette.
        bitmap_config.colorRamAddress = 0xD800;
        bitmap_session.setConfig(bitmap_config);
        QCOMPARE(
            bitmap_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kCharset) | StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        bitmap_config.colorRamAddress = -1;
        bitmap_session.setConfig(bitmap_config);
        static_cast<void>(bitmap_session.syncDirtyStages());

        ViceRipSession cold_bitmap_session;
        cold_bitmap_session.setSnapshot(snapshot_result.value());
        cold_bitmap_session.setConfig(bitmap_config);
        static_cast<void>(cold_bitmap_session.syncDirtyStages());
        assert_states_equivalent(*bitmap_session.previewState(), *cold_bitmap_session.previewState(), "Bitmap Hi-Res screen scrub");
    }

    // 7. Switching useTileTable true -> false.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        (*ram)[0x0400] = 200U; // Cell >= 68 in formulaic mode, clamped to 0 when tileCount=68.
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x01U);
        std::array<uint8_t, 64> vic_registers { };

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::fromRawMemory({ *ram }, color_ram, vic_registers, 0x03U, false, QStringLiteral("TileToggle"));
        QVERIFY(snapshot_result.isOk());

        ViceRipSession tile_table_session;
        tile_table_session.setSnapshot(snapshot_result.value());
        ViceRipConfig tile_config;
        tile_config.screenRamAddress = 0x0400U;
        tile_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        tile_config.tileTableAddress = 0x3000U;
        tile_config.tileSize = QSize(8, 8);
        tile_config.tileCount = 68;
        tile_table_session.setConfig(tile_config);
        static_cast<void>(tile_table_session.syncDirtyStages());
        tile_table_session.tileAtlasCache().sync(*tile_table_session.previewState());
        QCOMPARE(tile_table_session.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(tile_table_session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 0);

        tile_config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
        tile_table_session.setConfig(tile_config);
        const uint32_t executed = tile_table_session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kTileset));
        QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kMap));
        tile_table_session.tileAtlasCache().sync(*tile_table_session.previewState());
        QVERIFY(tile_table_session.tileAtlasCache().lastSyncedTileCount() > 0);

        QCOMPARE(tile_table_session.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(tile_table_session.previewState()->getTileProperties().size, QSize(1, 1));
        QCOMPARE(tile_table_session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 200);
    }

    // 8 & 10. Zero-undo-stack leak stress test (50 mutations across C128 banks, Bitmap, tiles, materials, maps)
    //         AND Incremental vs Cold Full-Rip Equivalence Oracle.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> c128_result
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf")));
        QVERIFY(c128_result.isOk());
        const std::shared_ptr<const ViceSnapshot> c128_snapshot = c128_result.value();

        ViceRipSession stress;
        stress.setSnapshot(c128_snapshot);
        ViceRipConfig stress_config = ViceRipSession::makeDefaultConfig(*c128_snapshot);
        VicePaletteOverrides stress_palette_overrides;
        stress.setConfig(stress_config);
        static_cast<void>(stress.syncDirtyStages());
        QCOMPARE(stress.previewState()->undoStack()->count(), 0);

        for (int step = 0; step < 50; ++step) {
            switch (step % 10) {
            case 0:
                stress_config.charsetOrBitmapAddress = static_cast<uint16_t>(
                    (static_cast<unsigned int>(step / 10) * 0x0800U) & 0xF800U);
                break;
            case 1:
                stress_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
                break;
            case 2:
                stress_config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
                stress_config.tileTableAddress = 0x2000U;
                stress_config.tileSize = QSize(2, 2);
                stress_config.tileCount = 32;
                stress_config.charMaterialsRamAddress = 0x3000;
                break;
            case 3:
                stress_config.mapRamAddress = 0x4000;
                stress_config.mapSize = QSize(20, 16);
                stress_config.mapLayout = ViceMapLayout::kRowMajorFlipY;
                break;
            case 4:
                stress_config.mapCropRect = QRect(1, 1, 10, 8);
                break;
            case 5:
                stress_config.ramBank = 1;
                break;
            case 6:
                stress_config.pictureRipMode = true;
                stress_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
                break;
            case 7:
                stress_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
                break;
            case 8:
                stress_config.pictureRipMode = false;
                stress_config.ramBank = 0;
                stress_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
                stress_config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
                stress_config.mapRamAddress = -1;
                stress_config.mapSize = QSize(40, 25);
                stress_config.charMaterialsRamAddress = -1;
                break;
            case 9:
                stress_palette_overrides.vicBgColors = std::array<uint8_t, 4> {
                    static_cast<uint8_t>(step & 0x0F),
                    2U,
                    4U,
                    6U,
                };
                stress_palette_overrides.globalForeground = static_cast<uint8_t>((step + 3) & 0x0F);
                stress.setPaletteOverrides(stress_palette_overrides);
                break;
            default:
                break;
            }
            stress.setConfig(stress_config);
            static_cast<void>(stress.syncDirtyStages());
            QCOMPARE(stress.previewState()->undoStack()->count(), 0);
        }

        // Differential Oracle: final incremental state must match a brand-new cold session byte-for-byte.
        ViceRipSession cold_oracle;
        cold_oracle.setSnapshot(c128_snapshot);
        cold_oracle.setPaletteOverrides(stress_palette_overrides);
        cold_oracle.setConfig(stress.config());
        static_cast<void>(cold_oracle.syncDirtyStages());
        assert_states_equivalent(*stress.previewState(), *cold_oracle.previewState(), "50-step differential oracle");
    }
}

void TestViceStudio::testViceRipSessionMapCropFinalization()
{
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;

    // Build a deterministic 2-bank C128 snapshot with distinct 40x25 map + color RAM cells.
    auto bank0 = std::make_unique<std::array<uint8_t, 65536>>();
    auto bank1 = std::make_unique<std::array<uint8_t, 65536>>();
    bank0->fill(0U);
    bank1->fill(0U);

    // Distinct charset bytes at $2000 so wantCharset = false fallback is distinguishable.
    for (size_t i = 0U; i < State::CHAR_BUFFER_SIZE; ++i) {
        (*bank0)[0x2000U + i] = static_cast<uint8_t>((i ^ 0xA5U) & 0xFFU);
    }

    std::array<uint8_t, 1024> color_ram { };
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t cell = static_cast<size_t>(y * 40 + x);
            (*bank0)[0x0400U + cell] = static_cast<uint8_t>((y * 7 + x * 3 + 1) & 0xFF);
            color_ram[cell] = static_cast<uint8_t>((x + y + 1) & 0x0F);
        }
    }

    std::array<uint8_t, 64> vic_registers { };
    vic_registers[0x11U] = 0x1BU;
    vic_registers[0x16U] = 0x08U;
    vic_registers[0x18U] = 0x18U;

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *bank0, *bank1 },
        color_ram,
        vic_registers,
        0x03U,
        true,
        QStringLiteral("CropTestSnap"));
    QVERIFY(snapshot_result.isOk());
    const std::shared_ptr<const ViceSnapshot> snapshot = snapshot_result.value();

    // 1. Auto-clear invariant on mapSize, mapRamAddress, mapLayout, ramBank, pictureRipMode.
    {
        ViceRipSession auto_session;
        auto_session.setSnapshot(snapshot);
        ViceRipConfig base_config;
        base_config.charsetOrBitmapAddress = 0x2000U;
        base_config.screenRamAddress = 0x0400U;
        base_config.mapSize = QSize(40, 25);
        auto_session.setConfig(base_config);
        static_cast<void>(auto_session.syncDirtyStages());

        auto verify_auto_clear = [&](auto mutator, const char* field_name) {
            ViceRipConfig cropped_config = auto_session.config();
            cropped_config.mapCropRect = QRect(2, 3, 8, 8);
            auto_session.setConfig(cropped_config);
            QVERIFY2(auto_session.config().mapCropRect == QRect(2, 3, 8, 8), field_name);

            ViceRipConfig mutated = auto_session.config();
            mutator(mutated);
            auto_session.setConfig(mutated);
            QVERIFY2(!auto_session.config().mapCropRect.has_value(), field_name);
        };

        verify_auto_clear([](ViceRipConfig& mutated_config) { mutated_config.mapSize = QSize(20, 15); }, "mapSize");
        verify_auto_clear([](ViceRipConfig& mutated_config) { mutated_config.mapRamAddress = 0x0800; }, "mapRamAddress");
        verify_auto_clear([](ViceRipConfig& mutated_config) { mutated_config.mapLayout = ViceMapLayout::kRowMajorFlipY; }, "mapLayout");
        verify_auto_clear([](ViceRipConfig& mutated_config) { mutated_config.ramBank = 1; }, "ramBank");
        verify_auto_clear([](ViceRipConfig& mutated_config) { mutated_config.pictureRipMode = true; }, "pictureRipMode");
    }

    // 2. Normalization & clamping (inverted, partially OOB, empty, full-map).
    {
        ViceRipSession normalization_session;
        normalization_session.setSnapshot(snapshot);
        ViceRipConfig norm_config;
        norm_config.charsetOrBitmapAddress = 0x2000U;
        norm_config.screenRamAddress = 0x0400U;
        norm_config.mapSize = QSize(40, 25);
        normalization_session.setConfig(norm_config);
        static_cast<void>(normalization_session.syncDirtyStages());

        norm_config.mapCropRect = QRect(10, 10, -4, -4);
        normalization_session.setConfig(norm_config);
        const std::optional<QRect> inverted = normalization_session.effectiveMapCropRect();
        QVERIFY(inverted.has_value());
        QVERIFY(inverted->width() > 0 && inverted->height() > 0);
        QVERIFY(QRect(0, 0, 40, 25).contains(*inverted));

        norm_config.mapCropRect = QRect(-2, -2, 10, 10);
        normalization_session.setConfig(norm_config);
        QCOMPARE(normalization_session.effectiveMapCropRect(), std::optional<QRect> { QRect(0, 0, 8, 8) });

        norm_config.mapCropRect = QRect(0, 0, 0, 0);
        normalization_session.setConfig(norm_config);
        QVERIFY(!normalization_session.effectiveMapCropRect().has_value());

        norm_config.mapCropRect = QRect(0, 0, 40, 25);
        normalization_session.setConfig(norm_config);
        QVERIFY(!normalization_session.effectiveMapCropRect().has_value());
    }

    // 3. Cropped buildFinalizedNewProjectState() & selective-import parity.
    ViceRipSession session;
    session.setSnapshot(snapshot);
    ViceRipConfig config;
    config.charsetOrBitmapAddress = 0x2000U;
    config.screenRamAddress = 0x0400U;
    config.mapSize = QSize(40, 25);
    config.mapCropRect = QRect(5, 4, 12, 10);
    session.setConfig(config);
    static_cast<void>(session.syncDirtyStages());

    // Confirm preview state remains non-destructively uncropped (40x25).
    QCOMPARE(session.previewState()->getMapSize(), QSize(40, 25));

    {
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importMap = true;
        selection.importVicColors = true;

        const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.errorMessage()));
        const State& finalized_state = *finalized.value();
        QCOMPARE(finalized_state.getMapSize(), QSize(12, 10));
        for (int dy = 0; dy < 10; ++dy) {
            for (int dx = 0; dx < 12; ++dx) {
                QCOMPARE(
                    finalized_state.getTileIndexFromMap(QPoint(dx, dy)),
                    session.previewState()->getTileIndexFromMap(QPoint(5 + dx, 4 + dy)));
                QCOMPARE(
                    finalized_state.getColorFromMap(QPoint(dx, dy)),
                    session.previewState()->getColorFromMap(QPoint(5 + dx, 4 + dy)));
            }
        }
    }

    // Selective-import parity: wantCharset = false (headless fallback) & wantMap = false (blank 40x25).
    {
        vchar64::ViceMergeSelection selection;
        selection.importCharset = false;
        selection.importMap = false;
        selection.importVicColors = true;

        const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(selection);
        QVERIFY(finalized.isOk());
        const State& finalized_state = *finalized.value();
        QCOMPARE(finalized_state.charset(), State::makeDefaultCharsetBuffer());
        QCOMPARE(finalized_state.getMapSize(), QSize(40, 25));
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 0x20);
    }

    // 4. Cropped buildFinalizedMergePayload() + ApplyViceMergeToState() + 1-step Undo/Redo.
    {
        vchar64::ViceMergeSelection selection;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.newMapName = QStringLiteral("CroppedTab");

        const vchar64::ViceMergePayload payload = session.buildFinalizedMergePayload(selection);
        QCOMPARE(payload.mapSize, QSize(12, 10));

        State target;
        target.clearUndoStack();
        const vchar64::Result<vchar64::ImportReport> merge_result
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));

        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));

        // Uncropped path restores full 40x25 map.
        config.mapCropRect.reset();
        session.setConfig(config);
        const vchar64::ViceMergePayload uncropped_payload = session.buildFinalizedMergePayload(selection);
        QCOMPARE(uncropped_payload.mapSize, QSize(40, 25));
    }
}

void TestViceStudio::testStarterRecipeRamboGameplay()
{
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipRecipe;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;

    const QString recipe_path = SourcePath(QStringLiteral("examples/rambo_gameplay.vchar64vice.json"));
    const QString rambo_path = SourcePath(QStringLiteral("tests/rambo-hiscores.vsf"));
    QVERIFY2(QFileInfo::exists(recipe_path), qPrintable(recipe_path));
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    QFile recipe_file(recipe_path);
    QVERIFY2(recipe_file.open(QIODevice::ReadOnly | QIODevice::Text), qPrintable(recipe_file.errorString()));
    const QByteArray recipe_bytes = recipe_file.readAll();

    const vchar64::Result<ViceRipRecipe> decoded = vchar64::vice::DeserializeViceRipRecipeJson(recipe_bytes);
    QVERIFY2(decoded.isOk(), qPrintable(decoded.isOk() ? QString() : decoded.errorMessage()));
    const ViceRipRecipe& recipe = decoded.value();

    // Ensure the checked-in starter recipe stays byte-for-byte canonical with SerializeViceRipRecipeJson().
    QCOMPARE(vchar64::vice::SerializeViceRipRecipeJson(recipe, /*compact=*/false), recipe_bytes);

    QCOMPARE(recipe.config.ramBank, 0);
    QCOMPARE(recipe.config.charsetOrBitmapAddress, uint16_t { 0xD000U });
    QCOMPARE(recipe.config.screenRamAddress, uint16_t { 0x4000U });
    QCOMPARE(recipe.config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    QCOMPARE(recipe.config.foregroundColorMode, static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL));
    QVERIFY(!recipe.config.pictureRipMode);
    QCOMPARE(recipe.config.tilesetMode, vchar64::vice::ViceTilesetMode::kTileTable);
    QCOMPARE(recipe.config.tileTableAddress, uint16_t { 0xEF00U });
    QCOMPARE(recipe.config.tileSize, QSize(8, 8));
    QCOMPARE(recipe.config.tileCount, 68);
    QCOMPARE(recipe.config.tileLayout, ViceTileLayout::kInterleavedRowMajorFlipY);
    QCOMPARE(recipe.config.mapRamAddress, int32_t { 0xE000 });
    QCOMPARE(recipe.config.mapSize, QSize(16, 238));
    QCOMPARE(recipe.config.mapLayout, ViceMapLayout::kRowMajorFlipY);
    QCOMPARE(recipe.config.mapCropRect, std::optional<QRect> { QRect(0, 119, 16, 119) });
    QCOMPARE(recipe.paletteOverrides.vicBgColors, (std::optional<std::array<uint8_t, 4>> { { 11U, 0U, 8U, 0U } }));
    QCOMPARE(recipe.paletteOverrides.globalForeground, std::optional<uint8_t> { 13U });

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.isOk() ? QString() : snapshot_result.errorMessage()));
    const std::shared_ptr<const ViceSnapshot> snapshot = snapshot_result.value();

    ViceRipSession session;
    session.setSnapshot(snapshot);
    session.setPaletteOverrides(recipe.paletteOverrides);
    session.setConfig(recipe.config);
    QVERIFY(session.syncDirtyStages() != 0U);
    QVERIFY(session.previewState() != nullptr);
    QCOMPARE(session.previewState()->getMapSize(), QSize(16, 238));
    QCOMPARE(session.effectiveMapCropRect(), std::optional<QRect> { QRect(0, 119, 16, 119) });

    vchar64::ViceMergeSelection selection;
    selection.importCharset = true;
    selection.importTileset = true;
    selection.importMap = true;
    selection.importVicColors = true;

    const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(selection);
    QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.errorMessage()));
    const State& finalized_state = *finalized.value();

    // Verify $D000 Multicolor charset bytes match snapshot RAM verbatim.
    QCOMPARE(finalized_state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    const uint8_t* const ram = snapshot->ramBankData(0);
    QCOMPARE(finalized_state.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(std::memcmp(finalized_state.charset().data(), ram + 0xD000U, State::CHAR_BUFFER_SIZE), 0);

    // Verify $1C90 gameplay palette ($D021=11, $D022=0, $D023=8, global FG=13).
    QCOMPARE(finalized_state.getGlobalColorForPen(State::PEN_BACKGROUND), 11);
    QCOMPARE(finalized_state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 0);
    QCOMPARE(finalized_state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 8);
    QCOMPARE(finalized_state.getGlobalColorForPen(State::PEN_FOREGROUND), 13);

    // Verify 68 8x8 Arbitrary Flip-Y tiles from $EF00.
    QCOMPARE(finalized_state.getTileProperties().size, QSize(8, 8));
    QCOMPARE(finalized_state.getTileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(finalized_state.maxTiles(), 68);
    QCOMPARE(finalized_state.getTileCharIndex(0, 2, 0), 0x00);
    QCOMPARE(finalized_state.getTileCharIndex(0, 3, 0), 0x01);
    QCOMPARE(finalized_state.getTileCharIndex(0, 4, 0), 0x02);
    QCOMPARE(finalized_state.getTileCharIndex(0, 5, 0), 0x03);
    QCOMPARE(finalized_state.getTileCharIndex(0, 6, 0), 0x04);

    // Verify 16x119 cropped map isolating RAM half 0 ($E000..$E76F) under kRowMajorFlipY.
    QCOMPARE(finalized_state.getMapSize(), QSize(16, 119));
    for (int x = 0; x < 16; ++x) {
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(x, 118)), static_cast<int>(ram[0xE000U + static_cast<size_t>(x)]));
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(x, 0)), static_cast<int>(ram[0xE760U + static_cast<size_t>(x)]));
    }
}

void TestViceStudio::testLiveScreenRamIgnoresCustomMapLayoutAnd16Bit()
{
    using vchar64::vice::RipDirtyStage;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;

    auto ram = std::make_unique<std::array<uint8_t, 65536>>();
    ram->fill(0U);
    std::array<uint8_t, 1024> color_ram { };
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t offset = static_cast<size_t>(y * 40 + x);
            (*ram)[0x0400U + offset] = static_cast<uint8_t>((y * 10 + x + 1) & 0xFF);
            color_ram[offset] = static_cast<uint8_t>((y + x + 1) & 0x0F);
        }
    }

    // Populate a 16-bit LE Flip-Y custom map at $E000 (4x3) with distinct values
    // so switching Custom Map -> Live Screen RAM -> Custom Map is unmistakably verifiable.
    constexpr uint32_t kCustomMapAddr = 0xE000U;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 4; ++col) {
            const size_t cell = static_cast<size_t>(row * 4 + col);
            const uint16_t cell_value = static_cast<uint16_t>(20 + row * 10 + col);
            (*ram)[kCustomMapAddr + cell * 2U] = static_cast<uint8_t>(cell_value & 0xFFU);
            (*ram)[kCustomMapAddr + cell * 2U + 1U] = static_cast<uint8_t>((cell_value >> 8U) & 0xFFU);
        }
    }

    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11U] = 0x1BU;
    vic_regs[0x16U] = 0x08U;
    vic_regs[0x18U] = 0x18U; // Screen $0400, Charset $2000.

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *ram },
        color_ram,
        vic_regs,
        0x03U,
        false,
        QStringLiteral("LiveScreenLayoutGateTest"));
    QVERIFY(snapshot_result.isOk());
    const std::shared_ptr<const ViceSnapshot> snapshot = snapshot_result.value();

    // 1. Direct RipMapBuffers() with mapRamAddress == -1 must ignore Flip-Y, Column-Major, and 16-bit LE.
    for (const ViceMapLayout stale_layout : { ViceMapLayout::kRowMajorFlipY, ViceMapLayout::kColumnMajor }) {
        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.mapRamAddress = -1;
        config.mapSize = QSize(40, 25);
        config.mapLayout = stale_layout;
        config.map16BitLE = true;

        const vchar64::vice::RippedMapData ripped = vchar64::vice::RipMapBuffers(
            ram->data(),
            color_ram.data(),
            config);
        QCOMPARE(ripped.mapSize, QSize(40, 25));
        QCOMPARE(ripped.mapCells.size(), size_t { 1000U });
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const size_t offset = static_cast<size_t>(y * 40 + x);
                QCOMPARE(ripped.mapCells[offset], static_cast<uint16_t>((*ram)[0x0400U + offset]));
                QCOMPARE(ripped.colorCells[offset], color_ram[offset]);
            }
        }
    }

    // 2. ViceRipSession transition: Custom Flip-Y 16-bit Map -> Live Screen RAM -> back to Custom Map.
    ViceRipSession session;
    session.setSnapshot(snapshot);
    ViceRipConfig config;
    config.charsetOrBitmapAddress = 0x2000U;
    config.screenRamAddress = 0x0400U;
    config.mapRamAddress = static_cast<int32_t>(kCustomMapAddr);
    config.mapSize = QSize(4, 3);
    config.mapLayout = ViceMapLayout::kRowMajorFlipY;
    config.map16BitLE = true;
    session.setConfig(config);
    QVERIFY(session.syncDirtyStages() != 0U);
    QCOMPARE(session.previewState()->getMapSize(), QSize(4, 3));
    // Under kRowMajorFlipY, visual row 0 reads RAM row 2 (values 40..43).
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 40);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 2)), 20);

    // Switch back to Live Screen RAM leaving remembered mapLayout/map16BitLE set.
    config.mapRamAddress = -1;
    config.mapSize = QSize(40, 25);
    session.setConfig(config);
    const uint32_t executed = session.syncDirtyStages();
    QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kMap));
    QCOMPARE(session.previewState()->getMapSize(), QSize(40, 25));
    for (int x = 0; x < 40; ++x) {
        QCOMPARE(
            session.previewState()->getTileIndexFromMap(QPoint(x, 0)),
            static_cast<int>((*ram)[0x0400U + static_cast<size_t>(x)]));
        QCOMPARE(
            session.previewState()->getTileIndexFromMap(QPoint(x, 24)),
            static_cast<int>((*ram)[0x0400U + 24U * 40U + static_cast<size_t>(x)]));
    }

    // Switching back to Custom RAM Map restores remembered Flip-Y + 16-bit LE seamlessly.
    config.mapRamAddress = static_cast<int32_t>(kCustomMapAddr);
    config.mapSize = QSize(4, 3);
    session.setConfig(config);
    QVERIFY(vchar64::vice::HasDirtyStage(session.syncDirtyStages(), RipDirtyStage::kMap));
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 40);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 2)), 20);
}

void TestViceStudio::testBuildFinalizedNewProjectStateHonorsImportTilesetFalse()
{
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;

    auto ram = std::make_unique<std::array<uint8_t, 65536>>();
    ram->fill(0U);
    for (size_t i = 0U; i < State::CHAR_BUFFER_SIZE; ++i) {
        (*ram)[0x2000U + i] = static_cast<uint8_t>((i + 0x11U) & 0xFFU);
    }

    // 300 2x2 arbitrary tiles at $3000 (1,200 bytes) and explicit non-default tile colors at $3800.
    constexpr uint16_t kTileTableAddress = 0x3000U;
    constexpr int32_t kTileColorsAddress = 0x3800;
    for (int tile = 0; tile < 300; ++tile) {
        for (int sub = 0; sub < 4; ++sub) {
            (*ram)[kTileTableAddress + static_cast<size_t>(tile * 4 + sub)] = static_cast<uint8_t>((tile + sub) & 0xFF);
        }
        (*ram)[static_cast<size_t>(kTileColorsAddress + tile)] = 0x05U; // Green (non-default).
    }

    // 16-bit LE 8x6 custom map at $4000 mixing valid <256 indices and >=256 arbitrary indices.
    constexpr int32_t kMapAddress = 0x4000;
    static constexpr std::array<uint16_t, 4> kCellPattern = { 12U, 256U, 42U, 299U };
    for (size_t cell = 0U; cell < 48U; ++cell) {
        const uint16_t cell_value = kCellPattern[cell % kCellPattern.size()];
        (*ram)[static_cast<size_t>(kMapAddress) + cell * 2U] = static_cast<uint8_t>(cell_value & 0xFFU);
        (*ram)[static_cast<size_t>(kMapAddress) + cell * 2U + 1U] = static_cast<uint8_t>((cell_value >> 8U) & 0xFFU);
    }

    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x0EU);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11U] = 0x1BU;
    vic_regs[0x16U] = 0x08U;
    vic_regs[0x18U] = 0x18U;

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *ram },
        color_ram,
        vic_regs,
        0x03U,
        false,
        QStringLiteral("ImportTilesetFalseTest"));
    QVERIFY(snapshot_result.isOk());

    ViceRipSession session;
    session.setSnapshot(snapshot_result.value());
    ViceRipConfig config;
    config.charsetOrBitmapAddress = 0x2000U;
    config.screenRamAddress = 0x0400U;
    config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    config.tileTableAddress = kTileTableAddress;
    config.tileSize = QSize(2, 2);
    config.tileCount = 300;
    config.tileOrCharColorRamAddress = kTileColorsAddress;
    config.mapRamAddress = kMapAddress;
    config.mapSize = QSize(8, 6);
    config.map16BitLE = true;
    session.setConfig(config);
    QVERIFY(session.syncDirtyStages() != 0U);
    QVERIFY(session.previewState()->isArbitraryTileLayout());
    QCOMPARE(session.previewState()->maxTiles(), 300);
    QCOMPARE(session.previewState()->tileColors()[0], uint8_t { 0x05U });
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(1, 0)), 256);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(3, 0)), 299);

    // Case A: importTileset == false && importMap == false -> clean 1x1 Formulaic, default tile colors,
    // blank 40x25 (0x20) map.
    {
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = false;
        selection.importMap = false;
        selection.importVicColors = true;

        const vchar64::Result<std::unique_ptr<State>> finalized_result
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.isOk() ? QString() : finalized_result.errorMessage()));
        const State& finalized_state = *finalized_result.value();
        QVERIFY(!finalized_state.isArbitraryTileLayout());
        QCOMPARE(finalized_state.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(finalized_state.getTileProperties().size, QSize(1, 1));
        QCOMPARE(finalized_state.maxTiles(), 256);
        QVERIFY(finalized_state.tileTable().empty());
        QCOMPARE(finalized_state.tileColors()[0], State::TILE_COLORS_DEFAULT);
        QCOMPARE(finalized_state.getMapSize(), QSize(40, 25));
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 0x20);
    }

    // Case B: headless caller requests importMap == true WITHOUT importTileset -> resets to 1x1 Formulaic
    // and clamps every map cell >= 256 to 0 while preserving cells < 256.
    {
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = false;
        selection.importMap = true;
        selection.importVicColors = true;

        const vchar64::Result<std::unique_ptr<State>> finalized_result
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.isOk() ? QString() : finalized_result.errorMessage()));
        const State& finalized_state = *finalized_result.value();
        QVERIFY(!finalized_state.isArbitraryTileLayout());
        QCOMPARE(finalized_state.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(finalized_state.getTileProperties().size, QSize(1, 1));
        QVERIFY(finalized_state.tileTable().empty());
        QCOMPARE(finalized_state.tileColors()[0], State::TILE_COLORS_DEFAULT);
        QCOMPARE(finalized_state.getMapSize(), QSize(8, 6));
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(1, 0)), 0); // 256 clamped -> 0.
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(2, 0)), 42);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(3, 0)), 0); // 299 clamped -> 0.
        for (const uint16_t cell : finalized_state.map()) {
            QVERIFY(cell < 256U);
        }
    }

    // Case C: cropped map + importTileset == false also clamps >= 256 cells cleanly.
    {
        config.mapCropRect = QRect(0, 0, 4, 3);
        session.setConfig(config);
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = false;
        selection.importMap = true;

        const vchar64::Result<std::unique_ptr<State>> finalized_result
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.isOk() ? QString() : finalized_result.errorMessage()));
        const State& finalized_state = *finalized_result.value();
        QVERIFY(!finalized_state.isArbitraryTileLayout());
        QVERIFY(finalized_state.tileTable().empty());
        QCOMPARE(finalized_state.getMapSize(), QSize(4, 3));
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(1, 0)), 0);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(2, 0)), 42);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(3, 0)), 0);
        for (const uint16_t cell : finalized_state.map()) {
            QVERIFY(cell < 256U);
        }
    }

    // Case D: control check — importTileset == true preserves the full 300 x 2x2 Arbitrary tileset & cells >= 256.
    {
        config.mapCropRect.reset();
        session.setConfig(config);
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = true;
        selection.importMap = true;

        const vchar64::Result<std::unique_ptr<State>> finalized_result
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.isOk() ? QString() : finalized_result.errorMessage()));
        const State& finalized_state = *finalized_result.value();
        QVERIFY(finalized_state.isArbitraryTileLayout());
        QCOMPARE(finalized_state.getTileProperties().size, QSize(2, 2));
        QCOMPARE(finalized_state.maxTiles(), 300);
        QCOMPARE(finalized_state.tileColors()[0], uint8_t { 0x05U });
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(1, 0)), 256);
        QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(3, 0)), 299);
    }
}

void TestViceStudio::testBuildFinalizedNewProjectStateBitmapWithoutMapPreservesIdentityMap()
{
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;

    auto ram = std::make_unique<std::array<uint8_t, 65536>>();
    ram->fill(0U);
    for (size_t i = 0U; i < 8000U; ++i) {
        (*ram)[0x2000U + i] = static_cast<uint8_t>((i * 7U + 3U) & 0xFFU);
    }
    for (size_t cell = 0U; cell < 1000U; ++cell) {
        (*ram)[0x0400U + cell] = 0x3AU;
    }

    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x05U);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11U] = 0x3BU; // BMM=1
    vic_regs[0x16U] = 0x18U; // MCM=1
    vic_regs[0x18U] = 0x18U; // Screen $0400, Bitmap $2000
    vic_regs[0x21U] = 0x06U;

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *ram },
        color_ram,
        vic_regs,
        0x03U,
        false,
        QStringLiteral("BitmapNoMapIdentityTest"));
    QVERIFY(snapshot_result.isOk());

    for (const State::CharacterMode bitmap_mode : {
             State::CHARACTER_MODE_BITMAP_HIRES,
             State::CHARACTER_MODE_BITMAP_MULTICOLOR }) {
        ViceRipSession session;
        session.setSnapshot(snapshot_result.value());
        ViceRipConfig config;
        config.pictureRipMode = true;
        config.characterMode = static_cast<uint8_t>(bitmap_mode);
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.colorRamAddress = -1;
        session.setConfig(config);
        QVERIFY(session.syncDirtyStages() != 0U);
        QVERIFY(session.previewState() != nullptr);
        QVERIFY(session.previewState()->isBitmapMode());

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importMap = false;
        selection.importVicColors = true;

        const vchar64::Result<std::unique_ptr<State>> finalized_result
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(
            finalized_result.isOk(),
            qPrintable(finalized_result.isOk() ? QString() : finalized_result.errorMessage()));
        const State& finalized_state = *finalized_result.value();
        QCOMPARE(finalized_state.characterMode(), bitmap_mode);
        QVERIFY(finalized_state.isBitmapMode());
        QCOMPARE(finalized_state.getMapSize(), QSize(40, 25));

        const State::MapBuffer& map_cells = finalized_state.map();
        QCOMPARE(map_cells.size(), size_t { 1000U });
        for (size_t cell = 0U; cell < 1000U; ++cell) {
            QCOMPARE(map_cells[cell], static_cast<uint16_t>(cell));
        }

        // Bitmap pixel data must remain intact while Screen RAM & Color RAM maps reset to defaults.
        QCOMPARE(finalized_state.charset().size(), size_t { 8000U });
        QCOMPARE(std::memcmp(finalized_state.charset().data(), ram->data() + 0x2000U, 8000U), 0);
        const State::ColorMapBuffer& color_map = finalized_state.colorMap();
        QCOMPARE(color_map.size(), size_t { 1000U });
        QVERIFY(std::all_of(color_map.begin(), color_map.end(), [](uint8_t color) {
            return color == State::TILE_COLORS_DEFAULT;
        }));
        const State::ScreenColorMapBuffer* const screen_colors = finalized_state.screenColorMapAt(0);
        QVERIFY(screen_colors != nullptr);
        QCOMPARE(screen_colors->size(), size_t { 1000U });
        QVERIFY(std::all_of(screen_colors->begin(), screen_colors->end(), [](uint8_t color) {
            return color == State::kDefaultScreenColor;
        }));
    }
}

void TestViceStudio::testPonytailAuditRegressions()
{
    using vchar64::vice::AnalyzeViceSnapshot;
    using vchar64::vice::CharsetDiscovery;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ScanViceMapDiscoveries;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;

    // 1. Finding #1: ViceRipSession::setConfig() clears stale mapCropRect on
    //    Live Screen RAM `screenRamAddress` scrubs (`mapRamAddress < 0`) and
    //    Custom Map `map16BitLE` toggles (`mapRamAddress >= 0`), while preserving
    //    the crop across unrelated changes.
    {
        const QString rambo_path = SourcePath(QStringLiteral("tests/rambo-hiscores.vsf"));
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.isOk() ? QString() : snapshot_result.errorMessage()));

        ViceRipSession session;
        session.setSnapshot(snapshot_result.value());
        ViceRipConfig config = ViceRipSession::makeDefaultConfig(*snapshot_result.value());
        config.mapRamAddress = -1;
        config.screenRamAddress = 0x0400U;
        config.mapSize = QSize(40, 25);
        config.map16BitLE = false;
        session.setConfig(config);
        QVERIFY(session.syncDirtyStages() != 0U);

        // Attach crop in Live Screen RAM mode.
        config.mapCropRect = QRect(4, 2, 16, 10);
        session.setConfig(config);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(4, 2, 16, 10)));
        QCOMPARE(session.effectiveMapCropRect(), std::optional<QRect>(QRect(4, 2, 16, 10)));

        // Control: toggling map16BitLE while in Live Screen RAM mode must NOT clear crop.
        config.map16BitLE = true;
        session.setConfig(config);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(4, 2, 16, 10)));

        // Scrubbing screenRamAddress in Live Screen RAM mode MUST clear stale mapCropRect.
        config.screenRamAddress = 0x4000U;
        session.setConfig(config);
        QVERIFY(!session.config().mapCropRect.has_value());
        QVERIFY(!session.effectiveMapCropRect().has_value());

        // Switch to Custom Map mode and attach a new crop.
        config.mapRamAddress = 0xE000;
        config.mapSize = QSize(16, 32);
        config.map16BitLE = false;
        config.mapCropRect.reset();
        session.setConfig(config);
        QVERIFY(session.syncDirtyStages() != 0U);

        config.mapCropRect = QRect(2, 4, 8, 12);
        session.setConfig(config);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(2, 4, 8, 12)));

        // Control: scrubbing screenRamAddress while in Custom Map mode must NOT clear crop.
        config.screenRamAddress = 0x0800U;
        session.setConfig(config);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(2, 4, 8, 12)));

        // Toggling map16BitLE in Custom Map mode MUST clear stale mapCropRect.
        config.map16BitLE = true;
        session.setConfig(config);
        QVERIFY(!session.config().mapCropRect.has_value());
        QVERIFY(!session.effectiveMapCropRect().has_value());
    }

    // 2. Finding #7: Pass-B map discovery excludes Pass-A charsets so charsets do not masquerade as maps.
    {
        const QString rambo_path = SourcePath(QStringLiteral("tests/rambo-hiscores.vsf"));
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY(snapshot_result.isOk());

        const ViceAnalysisResult pass_a = AnalyzeViceSnapshot(*snapshot_result.value(), 0);
        QVERIFY(!pass_a.wasCanceled);
        QVERIFY(!pass_a.charsets.empty());

        std::vector<std::pair<int, int>> exclude_ranges;
        for (const CharsetDiscovery& charset_discovery : pass_a.charsets) {
            exclude_ranges.emplace_back(static_cast<int>(charset_discovery.address), 2048);
        }

        const ViceMapScanResult pass_b = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            0,
            255,
            ViceMapLayout::kRowMajor,
            exclude_ranges);
        QVERIFY(!pass_b.wasCanceled);
        for (const MapDiscovery& map_discovery : pass_b.mapDiscoveries) {
            const uint32_t discovery_start = static_cast<uint32_t>(map_discovery.address);
            const uint32_t discovery_end = discovery_start + static_cast<uint32_t>(std::max(1, map_discovery.byteLength));
            QVERIFY(discovery_end <= 0xD000U || discovery_start >= 0xD800U);
            QVERIFY(discovery_end <= 0x7800U || discovery_start >= 0x8000U);
        }
    }
}

void TestViceStudio::testViceHeuristicsV2TilesetsBitmapsAndScenes()
{
    using vchar64::vice::AnalyzeViceSnapshot;
    using vchar64::vice::BitmapDiscovery;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::MemoryRegionKind;
    using vchar64::vice::ScanViceTilesetDiscoveries;
    using vchar64::vice::TilesetDiscovery;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSceneDiscovery;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetScanResult;

    // 1. rambo-hiscores.vsf: dormant $EF00 68x 8x8 Flip-Y tile table, Flip-Y map layout,
    //    kTileTable page classification, and synthesized Gameplay Scene Bundle.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> loaded
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-hiscores.vsf")));
        QVERIFY(loaded.isOk());

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);

        // Dormant $EF00 8x8 Flip-Y tile table discovered automatically.
        const TilesetDiscovery* rambo_tiles = nullptr;
        for (const TilesetDiscovery& ts : analysis.tilesets) {
            if (ts.address == 0xEF00U && ts.tileSize == QSize(8, 8)) {
                rambo_tiles = &ts;
                break;
            }
        }
        QVERIFY2(rambo_tiles != nullptr, "Expected automatic discovery of Rambo $EF00 8x8 tile table");
        QCOMPARE(rambo_tiles->sourceKind, TilesetSourceKind::kRamTileTable);
        QCOMPARE(rambo_tiles->charsetAddress, uint16_t { 0xD000U });
        QVERIFY(rambo_tiles->tileCount >= 67 && rambo_tiles->tileCount <= 68);
        QCOMPARE(rambo_tiles->layout, ViceTileLayout::kInterleavedRowMajorFlipY);
        QCOMPARE(analysis.pageMap[0xEF], MemoryRegionKind::kTileTable);

        // $E000 map layout inferred as Flip-Y with matching bottom-half unique crop.
        const MapDiscovery* rambo_map = nullptr;
        for (const MapDiscovery& mp : analysis.mapDiscoveries) {
            if (mp.address == 0xE000U && mp.width == 16 && mp.height == 238) {
                rambo_map = &mp;
                break;
            }
        }
        QVERIFY(rambo_map != nullptr);
        QVERIFY(rambo_map->layoutInferred);
        QCOMPARE(rambo_map->suggestedLayout, ViceMapLayout::kRowMajorFlipY);
        QCOMPARE(rambo_map->suggestedUniqueCrop, std::optional<QRect> { QRect(0, 119, 16, 119) });

        // Scene #0 is Live VIC-II; at least one Gameplay Scene Bundle pairs $D000 + $EF00 + $E000.
        QVERIFY(analysis.scenes.size() >= 2U);
        QVERIFY(analysis.scenes[0].isLiveVic);
        const ViceSceneDiscovery* gameplay_scene = nullptr;
        for (const ViceSceneDiscovery& scene : analysis.scenes) {
            if (!scene.isLiveVic && scene.hasTileset && scene.hasCustomMap
                && scene.recipe.config.charsetOrBitmapAddress == 0xD000U
                && scene.recipe.config.tileTableAddress == 0xEF00U) {
                gameplay_scene = &scene;
                break;
            }
        }
        QVERIFY2(gameplay_scene != nullptr, "Expected synthesized Rambo Gameplay Scene Bundle");
        QCOMPARE(gameplay_scene->recipe.config.tileSize, QSize(8, 8));
        QVERIFY(gameplay_scene->recipe.config.tileCount >= 67 && gameplay_scene->recipe.config.tileCount <= 68);
        QCOMPARE(gameplay_scene->recipe.config.tileLayout, ViceTileLayout::kInterleavedRowMajorFlipY);
        QCOMPARE(gameplay_scene->recipe.config.mapRamAddress, 0xE000);
        QCOMPARE(gameplay_scene->recipe.config.mapLayout, ViceMapLayout::kRowMajorFlipY);
        QVERIFY(gameplay_scene->recipe.paletteOverrides.vicBgColors.has_value());

        // Pass-B interactive tileset rescan + cancellation.
        const ViceTilesetScanResult pass_b_tiles = ScanViceTilesetDiscoveries(
            *loaded.value(),
            0,
            0xD000U,
            analysis.activeVic.screenRamAddress,
            true,
            analysis.mapDiscoveries);
        QVERIFY(!pass_b_tiles.wasCanceled);
        QVERIFY(!pass_b_tiles.tilesets.empty());

        std::atomic<bool> cancel_now { true };
        const ViceTilesetScanResult canceled_tiles = ScanViceTilesetDiscoveries(
            *loaded.value(),
            0,
            0xD000U,
            analysis.activeVic.screenRamAddress,
            true,
            analysis.mapDiscoveries,
            { },
            &cancel_now);
        QVERIFY(canceled_tiles.wasCanceled);
        QVERIFY(canceled_tiles.tilesets.empty());
    }

    // 2. boulder_dash-cave1.vsf: $3000 recognized as half-charset + native 2x2 16-col 2D-Sheet Formulaic tileset (y_off=1, 64 tiles).
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/boulder_dash-cave1.vsf")));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snapshot_result.value(), /*ramBank=*/0);
        QVERIFY(!analysis.wasCanceled);
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x3000U });
        QVERIFY(analysis.charsets[0].isHalfCharset);

        const TilesetDiscovery* boulder_dash_tileset = nullptr;
        for (const TilesetDiscovery& tileset_discovery : analysis.tilesets) {
            if (tileset_discovery.sourceKind == TilesetSourceKind::kFormulaicCharset
                && tileset_discovery.tileSize == QSize(2, 2)) {
                boulder_dash_tileset = &tileset_discovery;
                break;
            }
        }
        QVERIFY2(boulder_dash_tileset != nullptr, "Expected native 2D-Sheet 2x2 Formulaic detection on Boulder Dash");
        QCOMPARE(boulder_dash_tileset->screenOffsetY, 1);
        QCOMPARE(boulder_dash_tileset->formulaicLayoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(boulder_dash_tileset->tileInterleaved, 16);
        QCOMPARE(boulder_dash_tileset->tileCount, 64);
        QVERIFY(boulder_dash_tileset->isFormulaic);
        QCOMPARE(boulder_dash_tileset->extractedMapSize, QSize(20, 12));
        QVERIFY(boulder_dash_tileset->extractedTileTable.empty());
        QCOMPARE(boulder_dash_tileset->extractedMapCells.size(), static_cast<size_t>(20 * 12));

        // Verify applying the upgraded live-screen Scene Bundle builds a native 2x2 2D-Sheet State.
        QVERIFY(analysis.scenes.size() >= 2U);
        const ViceSceneDiscovery& upgraded = analysis.scenes[1];
        QVERIFY(upgraded.hasTileset);
        QCOMPARE(upgraded.recipe.config.tilesetMode, vchar64::vice::ViceTilesetMode::kFormulaic);
        QCOMPARE(upgraded.recipe.config.formulaicLayoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(upgraded.recipe.config.tileInterleaved, 16);
        ViceRipSession session;
        session.setSnapshot(snapshot_result.value());
        session.setConfig(upgraded.recipe.config);
        QVERIFY(session.syncDirtyStages() != 0U);
        QVERIFY(session.previewState() != nullptr);
        QCOMPARE(session.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(session.previewState()->getTileProperties().size, QSize(2, 2));
        QCOMPARE(session.previewState()->getTileProperties().interleaved, 16);
        QCOMPARE(session.previewState()->maxTiles(), 64);
        QCOMPARE(session.previewState()->getMapSize(), QSize(20, 12));
        // Confirm tile 18 resolves to exact Boulder Dash chars ($44, $45, $54, $55).
        QCOMPARE(session.previewState()->getTileCharIndex(18, 0, 0), 0x44);
        QCOMPARE(session.previewState()->getTileCharIndex(18, 1, 1), 0x55);
    }

    // 3. Synthetic dormant 8 KiB Bitmap detection (stride-320 vertical continuity).
    {
        std::array<uint8_t, 65536> ram { };
        // Paint smooth vertical gradients / stripes across 40x25 bitmap cells at $4000..$5F3F.
        for (int row = 0; row < 25; ++row) {
            for (int col = 0; col < 40; ++col) {
                const int cell = row * 40 + col;
                const uint8_t pattern = static_cast<uint8_t>(((col * 7 + (row / 2) * 3) & 0x7F) | 0x81);
                for (int pixel_y = 0; pixel_y < 8; ++pixel_y) {
                    const uint8_t shift = static_cast<uint8_t>((pixel_y < 4) ? pattern : static_cast<uint8_t>(pattern ^ 0x01U));
                    ram[static_cast<size_t>(0x4000 + cell * 8 + pixel_y)] = shift;
                }
            }
        }
        std::array<uint8_t, 1024> color_ram { };
        // Active text mode so $4000 bitmap is dormant.
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x14U);
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
            std::vector<std::array<uint8_t, 65536>> { ram },
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("synthetic_dormant_bitmap"));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snapshot_result.value(), /*ramBank=*/0);
        QVERIFY(!analysis.wasCanceled);
        bool found_bitmap_4000 = false;
        for (const BitmapDiscovery& bitmap : analysis.bitmaps) {
            if (bitmap.address == 0x4000U && !bitmap.isActiveVic) {
                found_bitmap_4000 = true;
                break;
            }
        }
        QVERIFY2(found_bitmap_4000, "Expected dormant 8 KiB bitmap detection at $4000");
        QCOMPARE(analysis.pageMap[0x40], MemoryRegionKind::kBitmap);
    }
}

void TestViceStudio::testFormulaicRipRecipeSessionAndMerge()
{
    using vchar64::vice::DeserializeViceRipRecipeJson;
    using vchar64::vice::RipDirtyStage;
    using vchar64::vice::RipFromViceSnapshot;
    using vchar64::vice::SerializeViceRipRecipe;
    using vchar64::vice::SerializeViceRipRecipeJson;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipRecipe;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTilesetMode;

    std::array<uint8_t, 65536> ram { };
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_registers { };
    for (int char_index = 0; char_index < 256; ++char_index) {
        for (int row = 0; row < 8; ++row) {
            ram[static_cast<size_t>(0x2000 + char_index * 8 + row)]
                = static_cast<uint8_t>((char_index ^ (row * 17)) & 0xFF);
        }
    }

    const auto stamp_tile_to_screen = [&](int tile_x, int tile_y, const State::TileProperties& tile_properties, int tile_id, uint8_t color) {
        const int tile_width = tile_properties.size.width();
        const int tile_height = tile_properties.size.height();
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int screen_index = (tile_y * tile_height + sub_y) * 40 + (tile_x * tile_width + sub_x);
                ram[static_cast<size_t>(0x0400 + screen_index)] = static_cast<uint8_t>(
                    State::formulaTileCharIndex(tile_properties, tile_id, sub_x, sub_y, 256));
                color_ram[static_cast<size_t>(screen_index)] = color;
            }
        }
    };

    const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
    stamp_tile_to_screen(0, 0, linear_2x2, 5, 0x0EU);
    stamp_tile_to_screen(1, 0, linear_2x2, 12, 0x07U);

    ram[0x5000] = 3U;
    ram[0x5001] = 17U;
    ram[0x5002] = 63U;
    ram[0x5003] = 99U; // >= 64 -> clamped to 0.

    ViceRipConfig linear_config;
    linear_config.charsetOrBitmapAddress = 0x2000U;
    linear_config.screenRamAddress = 0x0400U;
    linear_config.tilesetMode = ViceTilesetMode::kFormulaic;
    linear_config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
    linear_config.tileSize = QSize(2, 2);
    linear_config.tileInterleaved = 1;
    linear_config.mapSize = QSize(20, 12);

    State linear_state;
    const vchar64::Result<vchar64::ImportReport> linear_rip_result
        = RipFromViceSnapshot(linear_state, ram.data(), color_ram.data(), vic_registers.data(), linear_config);
    QVERIFY2(linear_rip_result.isOk(), qPrintable(linear_rip_result.errorMessage()));
    QCOMPARE(linear_state.getTileProperties(), linear_2x2);
    QCOMPARE(linear_state.maxTiles(), 64);
    QCOMPARE(linear_state.getTileIndexFromMap(QPoint(0, 0)), 5);
    QCOMPARE(linear_state.getTileIndexFromMap(QPoint(1, 0)), 12);
    QCOMPARE(linear_state.getColorFromMap(QPoint(0, 0)), 0x0E);
    QCOMPARE(linear_state.getColorFromMap(QPoint(1, 0)), 0x07);

    // Custom RAM map rip in Formulaic Interleaved +64 mode.
    ViceRipConfig interleaved_config = linear_config;
    interleaved_config.tileInterleaved = 64;
    interleaved_config.mapRamAddress = 0x5000;
    interleaved_config.mapSize = QSize(4, 2);

    State interleaved_state;
    const vchar64::Result<vchar64::ImportReport> interleaved_rip_result
        = RipFromViceSnapshot(interleaved_state, ram.data(), color_ram.data(), vic_registers.data(), interleaved_config);
    QVERIFY2(interleaved_rip_result.isOk(), qPrintable(interleaved_rip_result.errorMessage()));
    QCOMPARE(interleaved_state.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
    QCOMPARE(interleaved_state.getTileProperties().interleaved, 64);
    QCOMPARE(interleaved_state.getTileCharIndex(3, 0, 0), 3);
    QCOMPARE(interleaved_state.getTileCharIndex(3, 1, 0), 67);
    QCOMPARE(interleaved_state.getTileCharIndex(3, 0, 1), 131);
    QCOMPARE(interleaved_state.getTileCharIndex(3, 1, 1), 195);
    QCOMPARE(interleaved_state.getTileIndexFromMap(QPoint(0, 0)), 3);
    QCOMPARE(interleaved_state.getTileIndexFromMap(QPoint(1, 0)), 17);
    QCOMPARE(interleaved_state.getTileIndexFromMap(QPoint(2, 0)), 63);
    QCOMPARE(interleaved_state.getTileIndexFromMap(QPoint(3, 0)), 0);

    // 2. Live-screen 2D Sheet (16-col) reconstruction.
    const State::TileProperties sheet_2x2 { QSize(2, 2), 16, State::TILE_LAYOUT_FORMULA_SHEET, 0 };
    stamp_tile_to_screen(0, 0, sheet_2x2, 18, 0x0AU);
    stamp_tile_to_screen(1, 0, sheet_2x2, 24, 0x0DU);

    ViceRipConfig sheet_config = linear_config;
    sheet_config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA_SHEET;
    sheet_config.tileInterleaved = 16;

    State sheet_state;
    const vchar64::Result<vchar64::ImportReport> sheet_rip_result
        = RipFromViceSnapshot(sheet_state, ram.data(), color_ram.data(), vic_registers.data(), sheet_config);
    QVERIFY2(sheet_rip_result.isOk(), qPrintable(sheet_rip_result.errorMessage()));
    QCOMPARE(sheet_state.getTileProperties(), sheet_2x2);
    QCOMPARE(sheet_state.getTileIndexFromMap(QPoint(0, 0)), 18);
    QCOMPARE(sheet_state.getTileIndexFromMap(QPoint(1, 0)), 24);
    QCOMPARE(sheet_state.getTileCharIndex(18, 0, 0), 0x44);
    QCOMPARE(sheet_state.getTileCharIndex(18, 1, 1), 0x55);

    // 3. Recipe v2 JSON round-trip for Formulaic (Linear, Interleaved, 2D Sheet).
    for (const ViceRipConfig& sample_config : { linear_config, interleaved_config, sheet_config }) {
        ViceRipRecipe recipe;
        recipe.config = sample_config;
        const QJsonObject recipe_json = SerializeViceRipRecipe(recipe);
        QCOMPARE(recipe_json.value(QStringLiteral("schemaVersion")).toInt(), 2);
        QCOMPARE(recipe_json.value(QStringLiteral("useTileTable")).toBool(true), false);
        QCOMPARE(recipe_json.value(QStringLiteral("tilesetMode")).toInt(-1), static_cast<int>(ViceTilesetMode::kFormulaic));
        const QByteArray bytes = SerializeViceRipRecipeJson(recipe, /*compact=*/false);
        const vchar64::Result<ViceRipRecipe> parsed = DeserializeViceRipRecipeJson(bytes);
        QVERIFY2(parsed.isOk(), qPrintable(parsed.errorMessage()));
        QCOMPARE(parsed.value(), recipe);
    }

    // 4. Session dirty-stage tracking & finalize without Tileset drops Formulaic 2x2 back to 1x1.
    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
        { ram },
        color_ram,
        vic_registers,
        /*cia2Ora=*/0x03U,
        /*isC128=*/false,
        QStringLiteral("FormulaicTest"));
    QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));
    ViceRipSession session;
    session.setSnapshot(snapshot_result.value());
    session.setConfig(linear_config);
    QVERIFY(session.syncDirtyStages() != 0U);
    session.setConfig(sheet_config);
    const uint32_t dirty = session.syncDirtyStages();
    QVERIFY(vchar64::vice::HasDirtyStage(dirty, RipDirtyStage::kTileset));
    QVERIFY(vchar64::vice::HasDirtyStage(dirty, RipDirtyStage::kMap));
    QCOMPARE(session.previewState()->getTileProperties(), sheet_2x2);

    vchar64::ViceMergeSelection no_tileset_selection;
    no_tileset_selection.importCharset = true;
    no_tileset_selection.importTileset = false;
    no_tileset_selection.importMap = false;
    const vchar64::Result<std::unique_ptr<State>> finalized_1x1
        = session.buildFinalizedNewProjectState(no_tileset_selection);
    QVERIFY2(finalized_1x1.isOk(), qPrintable(finalized_1x1.errorMessage()));
    QCOMPARE(finalized_1x1.value()->getTileProperties(), (State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));

    // 5. Merge compatibility: matching Formulaic Sheet merges map directly; layout mismatch requires Tileset.
    vchar64::ViceMergeSelection all_selection;
    all_selection.importCharset = true;
    all_selection.importTileset = true;
    all_selection.importMap = true;
    const vchar64::ViceMergePayload sheet_payload = session.buildFinalizedMergePayload(all_selection);

    State matching_target;
    QVERIFY(matching_target.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(),
        State::makeDefaultTileColorsBuffer(),
        QSize(20, 12),
        { State::MapBuffer(240U, 0U) },
        { },
        sheet_2x2,
        { },
        State::CHARACTER_MODE_HIRES));
    const vchar64::ViceMergeCompatibility match_compatibility
        = vchar64::CheckViceMergeCompatibility(matching_target, sheet_payload);
    QVERIFY(match_compatibility.canMergeMap);

    State mismatched_target;
    QVERIFY(mismatched_target.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(),
        State::makeDefaultTileColorsBuffer(),
        QSize(20, 12),
        { State::MapBuffer(240U, 0U) },
        { },
        linear_2x2,
        { },
        State::CHARACTER_MODE_HIRES));
    const vchar64::ViceMergeCompatibility mismatch_compatibility
        = vchar64::CheckViceMergeCompatibility(mismatched_target, sheet_payload);
    QVERIFY(!mismatch_compatibility.canMergeMap);
    QVERIFY(mismatch_compatibility.canMergeMapIfTilesetImported);

    vchar64::ViceMergeSelection merge_tiles_and_map;
    merge_tiles_and_map.importTileset = true;
    merge_tiles_and_map.importMap = true;
    const vchar64::Result<vchar64::ImportReport> merge_result
        = vchar64::ApplyViceMergeToState(mismatched_target, sheet_payload, merge_tiles_and_map);
    QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
    QCOMPARE(mismatched_target.getTileProperties(), sheet_2x2);
    QCOMPARE(mismatched_target.getTileIndexFromMap(QPoint(0, 0)), 18);
    mismatched_target.undo();
    QCOMPARE(mismatched_target.getTileProperties(), linear_2x2);
}

void TestViceStudio::testFormulaicAndSeuckHeuristics()
{
    using vchar64::vice::AnalyzeViceSnapshot;
    using vchar64::vice::CharsetSeamLuts;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::MemoryRegionKind;
    using vchar64::vice::TilesetDiscovery;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSceneDiscovery;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTilesetMode;

    // 1. Synthetic SEUCK snapshot: structural $1A00 128x 5x5 blocks,
    //    $B749 per-tile colors, $0900 8x544 Flip-Y background map, and 1-click SEUCK Level scene.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = MakeSyntheticSeuckSnapshot();
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snapshot_result.value(), /*ramBank=*/0);
        QVERIFY(!analysis.wasCanceled);
        QVERIFY(analysis.activeVic.isSeuck);

        const TilesetDiscovery* seuck_tileset = nullptr;
        for (const TilesetDiscovery& tileset_discovery : analysis.tilesets) {
            if (tileset_discovery.sourceKind == TilesetSourceKind::kSeuckBlocks) {
                seuck_tileset = &tileset_discovery;
                break;
            }
        }
        QVERIFY2(seuck_tileset != nullptr, "Expected structural SEUCK 5x5 tileset discovery");
        QCOMPARE(seuck_tileset->address, uint16_t { 0x1A00U });
        QCOMPARE(seuck_tileset->charsetAddress, uint16_t { 0xF800U });
        QCOMPARE(seuck_tileset->tileSize, QSize(5, 5));
        QCOMPARE(seuck_tileset->tileCount, 128);
        QCOMPARE(seuck_tileset->tileColorRamAddress, int32_t { 0xB749 });

        const MapDiscovery* seuck_map = nullptr;
        for (const MapDiscovery& map_discovery : analysis.mapDiscoveries) {
            if (map_discovery.address == 0x0900U) {
                seuck_map = &map_discovery;
                break;
            }
        }
        QVERIFY2(seuck_map != nullptr, "Expected SEUCK $0900 background map discovery");
        QCOMPARE(seuck_map->width, 8);
        QCOMPARE(seuck_map->height, 544);
        QCOMPARE(seuck_map->suggestedLayout, ViceMapLayout::kRowMajorFlipY);
        QVERIFY(seuck_map->matchedLiveScreen);
        QCOMPARE(analysis.pageMap[0x1A], MemoryRegionKind::kTileTable);
        QCOMPARE(analysis.pageMap[0x09], MemoryRegionKind::kMapData);

        QVERIFY(analysis.scenes.size() >= 2U);
        const ViceSceneDiscovery& seuck_scene = analysis.scenes[1];
        QVERIFY(seuck_scene.hasTileset);
        QVERIFY(seuck_scene.hasCustomMap);
        QCOMPARE(seuck_scene.recipe.config.tilesetMode, ViceTilesetMode::kTileTable);
        QCOMPARE(seuck_scene.recipe.config.tileTableAddress, uint16_t { 0x1A00U });
        QCOMPARE(seuck_scene.recipe.config.tileSize, QSize(5, 5));
        QCOMPARE(seuck_scene.recipe.config.tileCount, 128);
        QCOMPARE(seuck_scene.recipe.config.tileOrCharColorRamAddress, int32_t { 0xB749 });
        QCOMPARE(seuck_scene.recipe.config.mapRamAddress, int32_t { 0x0900 });
        QCOMPARE(seuck_scene.recipe.config.mapSize, QSize(8, 544));
        QCOMPARE(seuck_scene.recipe.config.mapLayout, ViceMapLayout::kRowMajorFlipY);

        ViceRipSession session;
        session.setSnapshot(snapshot_result.value());
        session.setConfig(seuck_scene.recipe.config);
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->maxTiles(), 128);
        QCOMPARE(session.previewState()->getTileProperties().size, QSize(5, 5));
        QCOMPARE(session.previewState()->getMapSize(), QSize(8, 544));
        QCOMPARE(session.previewState()->tileColors()[1], uint8_t { 0x0AU });
    }

    // 2. Synthetic live-screen Linear 2x2 (4t..4t+3) + reverse-lookup RAM world map at $6000 (24x20).
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters();

        const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        for (int y = 0; y < 20; ++y) {
            for (int x = 0; x < 24; ++x) {
                const uint8_t tile_id = static_cast<uint8_t>(1 + ((x * 3 + y * 5) % 10));
                ram[static_cast<size_t>(0x6000 + y * 24 + x)] = tile_id;
                if (x < 20 && y < 12) {
                    for (int sub_y = 0; sub_y < 2; ++sub_y) {
                        for (int sub_x = 0; sub_x < 2; ++sub_x) {
                            const int screen_index = (y * 2 + sub_y) * 40 + (x * 2 + sub_x);
                            ram[static_cast<size_t>(0x0400 + screen_index)] = static_cast<uint8_t>(
                                State::formulaTileCharIndex(linear_2x2, tile_id, sub_x, sub_y, 256));
                        }
                    }
                }
            }
        }
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
            { ram },
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("SynthLinear2x2"));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snapshot_result.value(), /*ramBank=*/0);
        const TilesetDiscovery* linear_tileset = nullptr;
        for (const TilesetDiscovery& tileset_discovery : analysis.tilesets) {
            if (tileset_discovery.sourceKind == TilesetSourceKind::kFormulaicCharset) {
                linear_tileset = &tileset_discovery;
                break;
            }
        }
        QVERIFY2(linear_tileset != nullptr, "Expected live-screen Linear 2x2 Formulaic detection");
        QCOMPARE(linear_tileset->formulaicLayoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(linear_tileset->tileInterleaved, 1);
        QCOMPARE(linear_tileset->tileSize, QSize(2, 2));
        QCOMPARE(linear_tileset->tileCount, 64);

        bool found_world_map_6000 = false;
        for (const MapDiscovery& map_discovery : analysis.mapDiscoveries) {
            if (map_discovery.address == 0x6000U && map_discovery.width == 24 && map_discovery.matchedLiveScreen) {
                found_world_map_6000 = true;
                break;
            }
        }
        QVERIFY2(found_world_map_6000, "Expected reverse-lookup world map at $6000 for Formulaic live screen");
    }

    // 3. Synthetic live-screen Interleaved +64 2x2 (t, t+64, t+128, t+192) with 1-row HUD (offset_y = 1).
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0FU);
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters();

        for (int x = 0; x < 40; ++x) {
            ram[static_cast<size_t>(0x0400 + x)] = 0x20U;
        }
        const State::TileProperties interleaved_64 { QSize(2, 2), 64, State::TILE_LAYOUT_FORMULA, 0 };
        for (int y = 0; y < 12; ++y) {
            for (int x = 0; x < 20; ++x) {
                const int tile_id = 1 + ((x * 5 + y * 3) % 8);
                for (int sub_y = 0; sub_y < 2; ++sub_y) {
                    for (int sub_x = 0; sub_x < 2; ++sub_x) {
                        const int screen_index = (1 + y * 2 + sub_y) * 40 + (x * 2 + sub_x);
                        ram[static_cast<size_t>(0x0400 + screen_index)] = static_cast<uint8_t>(
                            State::formulaTileCharIndex(interleaved_64, tile_id, sub_x, sub_y, 256));
                    }
                }
            }
        }
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
            { ram },
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("SynthInterleaved64"));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snapshot_result.value(), /*ramBank=*/0);
        const TilesetDiscovery* interleaved_tileset = nullptr;
        for (const TilesetDiscovery& tileset_discovery : analysis.tilesets) {
            if (tileset_discovery.sourceKind == TilesetSourceKind::kFormulaicCharset) {
                interleaved_tileset = &tileset_discovery;
                break;
            }
        }
        QVERIFY2(interleaved_tileset != nullptr, "Expected live-screen Interleaved +64 Formulaic detection");
        QCOMPARE(interleaved_tileset->formulaicLayoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(interleaved_tileset->tileInterleaved, 64);
        QCOMPARE(interleaved_tileset->screenOffsetY, 1);
        QCOMPARE(interleaved_tileset->tileSize, QSize(2, 2));
    }

    // 4. Synthetic dormant Linear 2x2 charset detected via DetectFormulaicCharsets()
    //    AND negative control: standard 1x1 C64 ROM font yields zero Formulaic false positives.
    {
        std::array<uint8_t, 65536> ram { };
        constexpr std::array<uint8_t, 8> kLeftMasks { 0x1FU, 0x03U, 0x3DU, 0x07U, 0x55U, 0x2BU, 0x71U, 0x0FU };
        constexpr std::array<uint8_t, 8> kRightMasks { 0xF8U, 0xC0U, 0xBCU, 0xE0U, 0xAAU, 0xD4U, 0x8EU, 0xF0U };
        for (int tile_index = 0; tile_index < 24; ++tile_index) {
            const uint8_t left_fill = kLeftMasks[static_cast<size_t>(tile_index % 8)];
            const uint8_t right_fill = kRightMasks[static_cast<size_t>(tile_index % 8)];
            const int top_start = 1 + (tile_index % 4);
            const int bottom_end = 6 - (tile_index % 4);
            const uint8_t char_top_left = static_cast<uint8_t>(tile_index * 4 + 0);
            const uint8_t char_top_right = static_cast<uint8_t>(tile_index * 4 + 1);
            const uint8_t char_bottom_left = static_cast<uint8_t>(tile_index * 4 + 2);
            const uint8_t char_bottom_right = static_cast<uint8_t>(tile_index * 4 + 3);
            for (int row = 0; row < 8; ++row) {
                ram[static_cast<size_t>(0x2000 + char_top_left * 8 + row)] = (row >= top_start) ? left_fill : uint8_t { 0x00U };
                ram[static_cast<size_t>(0x2000 + char_top_right * 8 + row)] = (row >= top_start) ? right_fill : uint8_t { 0x00U };
                ram[static_cast<size_t>(0x2000 + char_bottom_left * 8 + row)] = (row <= bottom_end) ? left_fill : uint8_t { 0x00U };
                ram[static_cast<size_t>(0x2000 + char_bottom_right * 8 + row)] = (row <= bottom_end) ? right_fill : uint8_t { 0x00U };
            }
        }
        const std::unique_ptr<CharsetSeamLuts> seam_luts = vchar64::vice::BuildCharsetSeamLuts(
            ram.data() + 0x2000,
            /*is_multicolor=*/false);
        const std::vector<TilesetDiscovery> detected = vchar64::vice::DetectFormulaicCharsets(
            ram.data(),
            0x2000U,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            *seam_luts,
            { });
        QVERIFY2(!detected.empty(), "Expected dormant 2x2 Linear Formulaic charset detection");
        QCOMPARE(detected[0].tileSize, QSize(2, 2));
        QCOMPARE(detected[0].formulaicLayoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(detected[0].tileInterleaved, 1);

        QFile chargen(SourcePath(QStringLiteral("src/res/c64-chargen-uppercase.bin")));
        QVERIFY(chargen.open(QIODevice::ReadOnly));
        const QByteArray rom_bytes = chargen.read(2048);
        QCOMPARE(rom_bytes.size(), 2048);
        std::array<uint8_t, 65536> rom_ram { };
        std::memcpy(rom_ram.data() + 0x2000, rom_bytes.constData(), 2048U);
        const std::unique_ptr<CharsetSeamLuts> rom_seam_luts = vchar64::vice::BuildCharsetSeamLuts(
            rom_ram.data() + 0x2000,
            /*is_multicolor=*/false);
        const std::vector<TilesetDiscovery> rom_detected = vchar64::vice::DetectFormulaicCharsets(
            rom_ram.data(),
            0x2000U,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            *rom_seam_luts,
            { });
        QVERIFY2(rom_detected.empty(), "Standard 1x1 C64 ROM font must not produce Formulaic false positives");
    }
}

void TestViceStudio::testScreenAnchoredMapDiscoveryRealSnapshots()
{
    using vchar64::vice::FindMapsMatchingLiveScreen;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ScanViceMapDiscoveries;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetMode;

    // TC-01: Real Rambo (tests/rambo-game.vsf) via Pass-B ScanViceMapDiscoveries.
    // Verifies mid-scroll phase=(5,2), clipped borders (23/24), inclusive camX=10,
    // $EEE0..$EEFF 32B zero rewind, Flip-Y layout override, and duplicate-half crop.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-game.vsf")));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        ViceRipConfig config;
        config.ramBank = 0;
        config.charsetOrBitmapAddress = 0xD000U;
        config.screenRamAddress = 0x4000U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = 0xEF00U;
        config.tileSize = QSize(8, 8);
        config.tileCount = 67;
        config.tileLayout = ViceTileLayout::kInterleavedRowMajorFlipY;
        config.mapLayout = ViceMapLayout::kRowMajor; // Deliberately wrong UI default.

        const std::vector<std::pair<int, int>> excludes {
            { 0xD000, 2048 },
            { 0xEF00, 67 * 64 },
        };
        const ViceMapScanResult result = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/66,
            ViceMapLayout::kRowMajor,
            excludes,
            /*cancelFlag=*/nullptr,
            /*maxCandidates=*/12,
            &config);
        QVERIFY(!result.wasCanceled);
        QVERIFY(!result.mapDiscoveries.empty());

        const MapDiscovery& top = result.mapDiscoveries[0];
        QCOMPARE(top.address, uint16_t { 0xE000U });
        QCOMPARE(top.width, 16);
        QCOMPARE(top.height, 238);
        QCOMPARE(top.byteLength, 3808);
        QCOMPARE(top.suggestedLayout, ViceMapLayout::kRowMajorFlipY);
        QVERIFY(top.layoutInferred);
        QVERIFY(top.matchedLiveScreen);
        QVERIFY(!top.is16BitLE);
        QVERIFY(top.screenMatchRatio >= 0.95);
        QVERIFY(top.isDuplicateHalf);
        QVERIFY(top.nonDominantMatch >= 0.95);
        QCOMPARE(top.suggestedUniqueCrop, std::optional<QRect> { QRect(0, 119, 16, 119) });

        int e000_count = 0;
        for (const MapDiscovery& map_discovery : result.mapDiscoveries) {
            if (map_discovery.address == 0xE000U && map_discovery.width == 16) {
                ++e000_count;
            }
        }
        QCOMPARE(e000_count, 1);

        // Verify empty caller excludeRanges produces identical $E000 recovery via auto-exclusion.
        const ViceMapScanResult auto_excluded_result = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/66,
            ViceMapLayout::kRowMajor,
            { },
            /*cancelFlag=*/nullptr,
            /*maxCandidates=*/12,
            &config);
        QVERIFY(!auto_excluded_result.mapDiscoveries.empty());
        QCOMPARE(auto_excluded_result.mapDiscoveries[0].address, uint16_t { 0xE000U });
        QCOMPARE(auto_excluded_result.mapDiscoveries[0].width, 16);
        QCOMPARE(auto_excluded_result.mapDiscoveries[0].height, 238);
        QCOMPARE(auto_excluded_result.mapDiscoveries[0].suggestedLayout, ViceMapLayout::kRowMajorFlipY);
    }

    // TC-02: Synthetic SEUCK direct FindMapsMatchingLiveScreen
    // call with empty excludeRanges, proving auto-exclusion stops cleanly at $1A00.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = MakeSyntheticSeuckSnapshot();
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));
        const uint8_t* const ram = snapshot_result.value()->ramBankData(0);
        const uint8_t* const color_ram = snapshot_result.value()->colorRam().data();
        QVERIFY(ram != nullptr);

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0xF800U;
        config.screenRamAddress = 0xEC00U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = 0x1A00U;
        config.tileSize = QSize(5, 5);
        config.tileCount = 128;
        config.tileLayout = ViceTileLayout::kInterleavedRowMajor;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram,
            color_ram,
            config,
            { });
        QVERIFY(!discoveries.empty());
        const MapDiscovery& top = discoveries[0];
        QCOMPARE(top.address, uint16_t { 0x0900U });
        QCOMPARE(top.width, 8);
        QCOMPARE(top.height, 544);
        QCOMPARE(top.byteLength, 4352);
        QCOMPARE(top.suggestedLayout, ViceMapLayout::kRowMajorFlipY);
        QVERIFY(top.layoutInferred);
        QVERIFY(top.matchedLiveScreen);
        QVERIFY(!top.is16BitLE);
        QCOMPARE(top.screenMatchRatio, 1.0);
    }

    // TC-09: Negative Control (tests/boulder_dash-cave1.vsf) — object-ID cave RAM
    // must yield zero false-positive live matches.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/boulder_dash-cave1.vsf")));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x3000U;
        config.screenRamAddress = 0x0C00U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        config.tilesetMode = ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA_SHEET;
        config.tileSize = QSize(2, 2);
        config.tileInterleaved = 16;

        const std::vector<MapDiscovery> live_discoveries = FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            config,
            { });
        QVERIFY(live_discoveries.empty());

        const ViceMapScanResult pass_b = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/63,
            ViceMapLayout::kRowMajor,
            { },
            /*cancelFlag=*/nullptr,
            /*maxCandidates=*/12,
            &config);
        QVERIFY(!pass_b.wasCanceled);
        for (const MapDiscovery& map_discovery : pass_b.mapDiscoveries) {
            QVERIFY(!map_discovery.matchedLiveScreen);
        }
    }
}

void TestViceStudio::testScreenAnchoredMapDiscoveryColumnMajorAnd16BitLE()
{
    using vchar64::vice::AnalyzeViceSnapshot;
    using vchar64::vice::BuildCharsetSeamLuts;
    using vchar64::vice::CharsetSeamLuts;
    using vchar64::vice::DetectDormantTileTables;
    using vchar64::vice::DetectFormulaicCharsets;
    using vchar64::vice::FindMapsMatchingLiveScreen;
    using vchar64::vice::InferMapLayoutByVisualSeams;
    using vchar64::vice::InferredMapLayout;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::RipMapBuffers;
    using vchar64::vice::RippedMapData;
    using vchar64::vice::ScanViceMapDiscoveries;
    using vchar64::vice::ScanViceTilesetDiscoveries;
    using vchar64::vice::TilesetDiscovery;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceSceneDiscovery;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetMode;
    using vchar64::vice::ViceTilesetScanResult;

    // TC-03: Synthetic Column-Major Horizontal Scroller (kColumnMajor) with
    // non-zero scroll phase (1, 1), camera (12, 3), and ~10% sprite occlusion.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0FU);

        // Populate 2x2 Formulaic Linear charset at $2000 for tiles 1..40:
        // top/bottom rows vary smoothly by tile group so interior vertical seams
        // match strongly while column wraps (y=17 -> y=0) drop sharply.
        for (int tile_index = 1; tile_index <= 40; ++tile_index) {
            const uint8_t row_pattern = (tile_index <= 20) ? uint8_t { 0xAAU } : uint8_t { 0x55U };
            for (int sub_y = 0; sub_y < 2; ++sub_y) {
                for (int sub_x = 0; sub_x < 2; ++sub_x) {
                    const int char_index = tile_index * 4 + sub_y * 2 + sub_x;
                    for (int glyph_row = 0; glyph_row < 8; ++glyph_row) {
                        (*ram)[static_cast<size_t>(0x2000 + char_index * 8 + glyph_row)] = row_pattern;
                    }
                }
            }
        }

        constexpr int kMapAddress = 0x7000;
        constexpr int kMapWidth = 48;
        constexpr int kMapHeight = 18;
        // Hard invalid sentinels immediately before and after the map.
        for (int i = 0; i < 32; ++i) {
            (*ram)[static_cast<size_t>(kMapAddress - 32 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kMapAddress + kMapWidth * kMapHeight + i)] = 0xFFU;
        }
        for (int x = 0; x < kMapWidth; ++x) {
            for (int y = 0; y < kMapHeight; ++y) {
                // Upper rows (0..8) use tiles 1..20, lower rows (9..17) use tiles 21..40.
                const int row_tile_base = (y < 9) ? 1 : 21;
                const uint8_t tile_id = static_cast<uint8_t>(row_tile_base + ((x * 7 + y * 3 + (x / 4)) % 20));
                (*ram)[static_cast<size_t>(kMapAddress + x * kMapHeight + y)] = tile_id;
            }
        }

        // Render 40x25 Screen RAM at $0400 from cam=(12, 3), phase=(1, 1).
        const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        constexpr int kCameraX = 12;
        constexpr int kCameraY = 3;
        constexpr int kPhaseX = 1;
        constexpr int kPhaseY = 1;
        for (int screen_y = 0; screen_y < 25; ++screen_y) {
            const int relative_tile_y = (screen_y < kPhaseY) ? -1 : ((screen_y - kPhaseY) / 2);
            const int sub_y = (screen_y < kPhaseY) ? (2 - kPhaseY + screen_y) : ((screen_y - kPhaseY) % 2);
            const int map_y = kCameraY + relative_tile_y;
            for (int screen_x = 0; screen_x < 40; ++screen_x) {
                const int relative_tile_x = (screen_x < kPhaseX) ? -1 : ((screen_x - kPhaseX) / 2);
                const int sub_x = (screen_x < kPhaseX) ? (2 - kPhaseX + screen_x) : ((screen_x - kPhaseX) % 2);
                const int map_x = kCameraX + relative_tile_x;
                const uint8_t tile_id = (*ram)[static_cast<size_t>(kMapAddress + map_x * kMapHeight + map_y)];
                const int char_index = State::formulaTileCharIndex(linear_2x2, tile_id, sub_x, sub_y, 256);
                (*ram)[static_cast<size_t>(0x0400 + screen_y * 40 + screen_x)] = static_cast<uint8_t>(char_index);
            }
        }

        // Apply ~10% simulated software-sprite occlusion (22 of 228 full cells):
        // alternate between valid Formulaic sprite tile 61 (chars 0xF4..0xF7,
        // exercising Stage 4 fuzzy mismatch tolerance) and unmapped sprite bytes
        // 0xF5/0xF6 (exercising Stage 2 unmapped-cell skipping).
        for (int tile_row = 0; tile_row < 12; ++tile_row) {
            for (int tile_col = 0; tile_col < 19; ++tile_col) {
                if (((tile_row * 19 + tile_col) % 10) == 4) {
                    const int screen_origin_y = kPhaseY + tile_row * 2;
                    const int screen_origin_x = kPhaseX + tile_col * 2;
                    if (((tile_row + tile_col) & 1) == 0) {
                        (*ram)[static_cast<size_t>(0x0400 + screen_origin_y * 40 + screen_origin_x)] = 0xF4U;
                        (*ram)[static_cast<size_t>(0x0400 + screen_origin_y * 40 + screen_origin_x + 1)] = 0xF5U;
                        (*ram)[static_cast<size_t>(0x0400 + (screen_origin_y + 1) * 40 + screen_origin_x)] = 0xF6U;
                        (*ram)[static_cast<size_t>(0x0400 + (screen_origin_y + 1) * 40 + screen_origin_x + 1)] = 0xF7U;
                    } else {
                        (*ram)[static_cast<size_t>(0x0400 + screen_origin_y * 40 + screen_origin_x)] = 0xF5U;
                        (*ram)[static_cast<size_t>(0x0400 + screen_origin_y * 40 + screen_origin_x + 1)] = 0xF6U;
                    }
                }
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.tilesetMode = ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
        config.tileSize = QSize(2, 2);
        config.tileInterleaved = 1;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(!discoveries.empty());
        const MapDiscovery& top = discoveries[0];
        QCOMPARE(top.address, uint16_t { 0x7000U });
        QCOMPARE(top.width, kMapWidth);
        QCOMPARE(top.height, kMapHeight);
        QCOMPARE(top.byteLength, kMapWidth * kMapHeight);
        QCOMPARE(top.suggestedLayout, ViceMapLayout::kColumnMajor);
        QVERIFY(top.layoutInferred);
        QVERIFY(top.matchedLiveScreen);
        QVERIFY(!top.is16BitLE);
        QVERIFY(top.screenMatchRatio >= 0.85 && top.screenMatchRatio < 1.0);
    }

    // TC-04: Synthetic 16-bit LE Map (tileCount = 300) with aliased tiles,
    // per-tile Color RAM disambiguation (hardware & custom RAM), Pass-B merge,
    // tileCount <= 256 16-bit LE branch, paired_maps 1-byte consumer safety, and
    // RipMapBuffers 16-bit LE fidelity.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x01U);

        // 2x2 Arbitrary Tile Table at $3000 with 300 tiles ($3000..$34AF) and
        // per-tile colors at $3600..$372B.
        constexpr int kTileTableAddress = 0x3000;
        constexpr int kTileColorsAddress = 0x3600;
        constexpr int kTileCount = 300;
        for (int tile_index = 0; tile_index < kTileCount; ++tile_index) {
            const uint8_t char_top_left = static_cast<uint8_t>(1 + (tile_index % 120));
            const uint8_t char_top_right = static_cast<uint8_t>(121 + (tile_index / 120) * 31 + (tile_index % 29));
            const uint8_t char_bottom_left = static_cast<uint8_t>(1 + ((tile_index * 7 + 3) % 250));
            const uint8_t char_bottom_right = static_cast<uint8_t>(1 + ((tile_index * 13 + 5) % 250));
            (*ram)[static_cast<size_t>(kTileTableAddress + tile_index * 4 + 0)] = char_top_left;
            (*ram)[static_cast<size_t>(kTileTableAddress + tile_index * 4 + 1)] = char_top_right;
            (*ram)[static_cast<size_t>(kTileTableAddress + tile_index * 4 + 2)] = char_bottom_left;
            (*ram)[static_cast<size_t>(kTileTableAddress + tile_index * 4 + 3)] = char_bottom_right;
            (*ram)[static_cast<size_t>(kTileColorsAddress + tile_index)] = static_cast<uint8_t>(1 + (tile_index % 14));
        }
        // Aliased Pair A: Tile 5 & Tile 275 share identical 4 chars, distinct colors (2 vs 5).
        for (int sub_offset = 0; sub_offset < 4; ++sub_offset) {
            (*ram)[static_cast<size_t>(kTileTableAddress + 275 * 4 + sub_offset)]
                = (*ram)[static_cast<size_t>(kTileTableAddress + 5 * 4 + sub_offset)];
        }
        (*ram)[static_cast<size_t>(kTileColorsAddress + 5)] = 2U;
        (*ram)[static_cast<size_t>(kTileColorsAddress + 275)] = 5U;

        // Aliased Pair B: Tile 12 & Tile 280 share identical 4 chars AND identical color (7).
        for (int sub_offset = 0; sub_offset < 4; ++sub_offset) {
            (*ram)[static_cast<size_t>(kTileTableAddress + 280 * 4 + sub_offset)]
                = (*ram)[static_cast<size_t>(kTileTableAddress + 12 * 4 + sub_offset)];
        }
        (*ram)[static_cast<size_t>(kTileColorsAddress + 12)] = 7U;
        (*ram)[static_cast<size_t>(kTileColorsAddress + 280)] = 7U;

        // 24x20 16-bit LE Row-Major map at $8000..$83BF (960 bytes), bounded by 0xFFFF,
        // plus a swapped-alias decoy at $9000..$93BF (swapping Tile 5 <-> Tile 275)
        // so Color RAM disambiguation is proven non-vacuously.
        constexpr int kMapAddress = 0x8000;
        constexpr int kSwappedDecoyAddress = 0x9000;
        constexpr int kMapWidth = 24;
        constexpr int kMapHeight = 20;
        for (int i = 0; i < 16; ++i) {
            (*ram)[static_cast<size_t>(kMapAddress - 16 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kMapAddress + kMapWidth * kMapHeight * 2 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kSwappedDecoyAddress - 16 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kSwappedDecoyAddress + kMapWidth * kMapHeight * 2 + i)] = 0xFFU;
        }
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                uint16_t tile_id = static_cast<uint16_t>(1 + ((x * 11 + y * 19) % 298));
                if (y >= 5 && y <= 12 && x == 4) {
                    tile_id = 275U;
                } else if (y >= 5 && y <= 12 && x == 5) {
                    tile_id = 5U;
                } else if (x == 6 && y == 6) {
                    tile_id = 280U;
                } else if (x == 7 && y == 6) {
                    tile_id = 12U;
                }
                const size_t cell_address = static_cast<size_t>(kMapAddress + (y * kMapWidth + x) * 2);
                (*ram)[cell_address] = static_cast<uint8_t>(tile_id & 0xFFU);
                (*ram)[cell_address + 1U] = static_cast<uint8_t>((tile_id >> 8U) & 0xFFU);

                uint16_t decoy_tile_id = tile_id;
                if (decoy_tile_id == 275U) {
                    decoy_tile_id = 5U;
                } else if (decoy_tile_id == 5U) {
                    decoy_tile_id = 275U;
                }
                const size_t decoy_cell_address = static_cast<size_t>(kSwappedDecoyAddress + (y * kMapWidth + x) * 2);
                (*ram)[decoy_cell_address] = static_cast<uint8_t>(decoy_tile_id & 0xFFU);
                (*ram)[decoy_cell_address + 1U] = static_cast<uint8_t>((decoy_tile_id >> 8U) & 0xFFU);
            }
        }

        // Render sub-viewport (camX = 2, camY = 4) onto full 40x25 Screen RAM $0400,
        // hardware Color RAM, and custom RAM-backed Color RAM at $6000.
        constexpr int kCameraX = 2;
        constexpr int kCameraY = 4;
        for (int screen_y = 0; screen_y < 25; ++screen_y) {
            const int map_y = kCameraY + (screen_y / 2);
            const int sub_y = screen_y % 2;
            for (int screen_x = 0; screen_x < 40; ++screen_x) {
                const int map_x = kCameraX + (screen_x / 2);
                const int sub_x = screen_x % 2;
                const size_t cell_address = static_cast<size_t>(kMapAddress + (map_y * kMapWidth + map_x) * 2);
                const uint16_t tile_id = static_cast<uint16_t>(
                    static_cast<uint16_t>((*ram)[cell_address])
                    | static_cast<uint16_t>(static_cast<uint16_t>((*ram)[cell_address + 1U]) << 8U));
                const uint8_t char_index
                    = (*ram)[static_cast<size_t>(kTileTableAddress + static_cast<int>(tile_id) * 4 + sub_y * 2 + sub_x)];
                const uint8_t tile_color = (*ram)[static_cast<size_t>(kTileColorsAddress + static_cast<int>(tile_id))];
                const size_t screen_index = static_cast<size_t>(screen_y * 40 + screen_x);
                (*ram)[0x0400U + screen_index] = char_index;
                color_ram[screen_index] = tile_color;
                (*ram)[0x6000U + screen_index] = tile_color;
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = kTileTableAddress;
        config.tileOrCharColorRamAddress = kTileColorsAddress;
        config.tileSize = QSize(2, 2);
        config.tileCount = kTileCount;
        config.tileLayout = ViceTileLayout::kInterleavedRowMajor;

        // 4a. Direct FindMapsMatchingLiveScreen with hardware Color RAM:
        // $8000 must strictly outrank the swapped-alias decoy at $9000.
        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(discoveries.size() >= 2U);
        const MapDiscovery& top = discoveries[0];
        QCOMPARE(top.address, uint16_t { 0x8000U });
        QCOMPARE(top.width, kMapWidth);
        QCOMPARE(top.height, kMapHeight);
        QCOMPARE(top.byteLength, kMapWidth * kMapHeight * 2);
        QCOMPARE(top.suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(top.layoutInferred);
        QVERIFY(top.matchedLiveScreen);
        QVERIFY(top.is16BitLE);
        QCOMPARE(top.screenMatchRatio, 1.0);
        const auto decoy_it = std::find_if(
            discoveries.begin(),
            discoveries.end(),
            [](const MapDiscovery& map_discovery) { return map_discovery.address == uint16_t { 0x9000U }; });
        QVERIFY(decoy_it != discoveries.end());
        QVERIFY(decoy_it->screenMatchRatio < 1.0);
        QVERIFY(top.score > decoy_it->score);

        // 4a-ii. Custom RAM-backed colorRamAddress = 0x6000 with nullptr hardware color_ram
        // must also narrow aliases so $8000 strictly outranks $9000.
        ViceRipConfig custom_color_ram_config = config;
        custom_color_ram_config.colorRamAddress = 0x6000;
        const std::vector<MapDiscovery> custom_color_ram_discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            /*color_ram_1024=*/nullptr,
            custom_color_ram_config,
            { });
        QVERIFY(custom_color_ram_discoveries.size() >= 2U);
        QCOMPARE(custom_color_ram_discoveries[0].address, uint16_t { 0x8000U });
        QVERIFY(custom_color_ram_discoveries[0].is16BitLE);
        QCOMPARE(custom_color_ram_discoveries[0].screenMatchRatio, 1.0);
        const auto custom_decoy_it = std::find_if(
            custom_color_ram_discoveries.begin(),
            custom_color_ram_discoveries.end(),
            [](const MapDiscovery& map_discovery) { return map_discovery.address == uint16_t { 0x9000U }; });
        QVERIFY(custom_decoy_it != custom_color_ram_discoveries.end());
        QVERIFY(custom_decoy_it->screenMatchRatio < 1.0);
        QVERIFY(custom_color_ram_discoveries[0].score > custom_decoy_it->score);

        // 4a-iii. Mismatched-color fallback: color 0x0F matches neither Tile 5 (2)
        // nor Tile 275 (5), so the unfiltered char equivalence class is retained
        // and both $8000 and $9000 achieve 100% match.
        std::array<uint8_t, 1024> wrong_color_ram { };
        wrong_color_ram.fill(0x0FU);
        const std::vector<MapDiscovery> fallback_discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            wrong_color_ram.data(),
            config,
            { });
        QVERIFY(fallback_discoveries.size() >= 2U);
        QCOMPARE(fallback_discoveries[0].screenMatchRatio, 1.0);
        QCOMPARE(fallback_discoveries[1].screenMatchRatio, 1.0);

        // 4b. Pass-B ScanViceMapDiscoveries with &config (unclamped tileCount=300).
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters();
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
            { *ram },
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("Synth16BitLE"));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        const ViceMapScanResult pass_b = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/299,
            ViceMapLayout::kRowMajor,
            { },
            /*cancelFlag=*/nullptr,
            /*maxCandidates=*/12,
            &config);
        QVERIFY(!pass_b.wasCanceled);
        QVERIFY(!pass_b.mapDiscoveries.empty());
        QCOMPARE(pass_b.mapDiscoveries[0].address, uint16_t { 0x8000U });
        QCOMPARE(pass_b.mapDiscoveries[0].width, kMapWidth);
        QCOMPARE(pass_b.mapDiscoveries[0].height, kMapHeight);
        QVERIFY(pass_b.mapDiscoveries[0].is16BitLE);
        QVERIFY(!pass_b.mapDiscoveries[0].isDuplicateHalf);
        QVERIFY(!pass_b.mapDiscoveries[0].suggestedUniqueCrop.has_value());
        for (size_t i = 1U; i < pass_b.mapDiscoveries.size(); ++i) {
            const MapDiscovery& other = pass_b.mapDiscoveries[i];
            const int overlap = std::min(static_cast<int>(other.address) + other.byteLength, kMapAddress + 960)
                - std::max(static_cast<int>(other.address), kMapAddress);
            QVERIFY(overlap <= 0 || overlap * 2 < std::min(other.byteLength, 960));
        }

        // 4b-ii. activeConfig.map16BitLE == true with tileCount <= 256 (128 tiles)
        // exercises the cell_bytes = 2-first branch and 16-bit overlap dedup.
        {
            auto ram_128 = std::make_unique<std::array<uint8_t, 65536>>(*ram);
            for (int y = 0; y < kMapHeight; ++y) {
                for (int x = 0; x < kMapWidth; ++x) {
                    const uint16_t tile_id = static_cast<uint16_t>(1 + ((x * 7 + y * 13) % 120));
                    const size_t cell_address = static_cast<size_t>(kMapAddress + (y * kMapWidth + x) * 2);
                    (*ram_128)[cell_address] = static_cast<uint8_t>(tile_id & 0xFFU);
                    (*ram_128)[cell_address + 1U] = 0U;
                }
            }
            for (int screen_y = 0; screen_y < 25; ++screen_y) {
                const int map_y = kCameraY + (screen_y / 2);
                const int sub_y = screen_y % 2;
                for (int screen_x = 0; screen_x < 40; ++screen_x) {
                    const int map_x = kCameraX + (screen_x / 2);
                    const int sub_x = screen_x % 2;
                    const uint16_t tile_id = (*ram_128)[static_cast<size_t>(kMapAddress + (map_y * kMapWidth + map_x) * 2)];
                    (*ram_128)[static_cast<size_t>(0x0400 + screen_y * 40 + screen_x)]
                        = (*ram_128)[static_cast<size_t>(kTileTableAddress + static_cast<int>(tile_id) * 4 + sub_y * 2 + sub_x)];
                }
            }
            ViceRipConfig config_128 = config;
            config_128.tileCount = 128;
            config_128.map16BitLE = true;
            config_128.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
            config_128.tileOrCharColorRamAddress = -1;
            const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_128_result = ViceSnapshot::fromRawMemory(
                { *ram_128 },
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("Synth16BitLE128"));
            QVERIFY2(snapshot_128_result.isOk(), qPrintable(snapshot_128_result.errorMessage()));
            const ViceMapScanResult scan_result_128 = ScanViceMapDiscoveries(
                *snapshot_128_result.value(),
                /*ramBank=*/0,
                /*maxTileIndex=*/127,
                ViceMapLayout::kRowMajor,
                { },
                /*cancelFlag=*/nullptr,
                /*maxCandidates=*/12,
                &config_128);
            QVERIFY(!scan_result_128.mapDiscoveries.empty());
            QCOMPARE(scan_result_128.mapDiscoveries[0].address, uint16_t { 0x8000U });
            QVERIFY(scan_result_128.mapDiscoveries[0].is16BitLE);
            for (size_t i = 1U; i < scan_result_128.mapDiscoveries.size(); ++i) {
                const MapDiscovery& other = scan_result_128.mapDiscoveries[i];
                const int overlap = std::min(static_cast<int>(other.address) + other.byteLength, kMapAddress + 960)
                    - std::max(static_cast<int>(other.address), kMapAddress);
                QVERIFY(overlap <= 0 || overlap * 2 < std::min(other.byteLength, 960));
            }
        }

        // 4c. 1-byte paired_maps consumers safely skip 16-bit LE discoveries without altering results.
        const std::vector<MapDiscovery> paired_16bit { top };
        const std::unique_ptr<CharsetSeamLuts> seam_luts = BuildCharsetSeamLuts(
            ram->data() + 0x2000,
            /*is_multicolor=*/false);
        const std::vector<TilesetDiscovery> dormant_with_16bit = DetectDormantTileTables(
            ram->data(),
            0x2000U,
            *seam_luts,
            paired_16bit,
            { });
        const std::vector<TilesetDiscovery> dormant_without_paired = DetectDormantTileTables(
            ram->data(),
            0x2000U,
            *seam_luts,
            { },
            { });
        QCOMPARE(dormant_with_16bit.size(), dormant_without_paired.size());
        QVERIFY(dormant_with_16bit == dormant_without_paired);

        const std::vector<TilesetDiscovery> formulaic_with_16bit = DetectFormulaicCharsets(
            ram->data(),
            0x2000U,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            *seam_luts,
            paired_16bit);
        const std::vector<TilesetDiscovery> formulaic_without_paired = DetectFormulaicCharsets(
            ram->data(),
            0x2000U,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            *seam_luts,
            { });
        QCOMPARE(formulaic_with_16bit.size(), formulaic_without_paired.size());
        QVERIFY(formulaic_with_16bit == formulaic_without_paired);

        TilesetDiscovery probe_tileset;
        probe_tileset.sourceKind = TilesetSourceKind::kRamTileTable;
        probe_tileset.address = kTileTableAddress;
        probe_tileset.tileSize = QSize(2, 2);
        probe_tileset.tileCount = kTileCount;
        const InferredMapLayout inferred = InferMapLayoutByVisualSeams(
            ram->data(),
            top,
            probe_tileset,
            *seam_luts);
        QVERIFY(!inferred.confident);
        QCOMPARE(inferred.layout, ViceMapLayout::kRowMajor);

        const ViceTilesetScanResult tileset_scan = ScanViceTilesetDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            0x2000U,
            0x0400U,
            /*isMulticolor=*/false,
            paired_16bit);
        QVERIFY(!tileset_scan.wasCanceled);

        // 4d. RipMapBuffers round-trip preserves 16-bit LE tile IDs >= 256, and
        // Pass-A AnalyzeViceSnapshot exercises Stage 3's 8-bit -> 16-bit LE fallback
        // plus SynthesizeSceneBundles map16BitLE propagation.
        ViceRipConfig rip_config = config;
        rip_config.mapRamAddress = kMapAddress;
        rip_config.mapSize = QSize(kMapWidth, kMapHeight);
        rip_config.mapLayout = top.suggestedLayout;
        rip_config.map16BitLE = top.is16BitLE;
        const RippedMapData ripped_map = RipMapBuffers(ram->data(), color_ram.data(), rip_config);
        QCOMPARE(ripped_map.mapSize, QSize(kMapWidth, kMapHeight));
        QCOMPARE(ripped_map.mapCells[static_cast<size_t>(6 * kMapWidth + 4)], uint16_t { 275U });
        QCOMPARE(ripped_map.mapCells[static_cast<size_t>(6 * kMapWidth + 6)], uint16_t { 280U });

        {
            auto pass_a_ram = std::make_unique<std::array<uint8_t, 65536>>();
            pass_a_ram->fill(0U);
            std::array<uint8_t, 1024> pass_a_color_ram { };
            pass_a_color_ram.fill(0x0EU);
            const std::array<uint8_t, 64> pass_a_vic_registers = MakeStandardTextVicRegisters();

            constexpr int kPassAMapAddress = 0x6000;
            constexpr int kPassAMapWidth = 24;
            constexpr int kPassAMapHeight = 20;
            for (int i = 0; i < 16; ++i) {
                (*pass_a_ram)[static_cast<size_t>(kPassAMapAddress - 16 + i)] = 0xFFU;
                (*pass_a_ram)[static_cast<size_t>(kPassAMapAddress + kPassAMapWidth * kPassAMapHeight * 2 + i)] = 0xFFU;
            }
            const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
            for (int y = 0; y < kPassAMapHeight; ++y) {
                for (int x = 0; x < kPassAMapWidth; ++x) {
                    const uint16_t tile_id = static_cast<uint16_t>(1 + ((x * 3 + y * 5) % 10));
                    const size_t cell_address = static_cast<size_t>(kPassAMapAddress + (y * kPassAMapWidth + x) * 2);
                    (*pass_a_ram)[cell_address] = static_cast<uint8_t>(tile_id & 0xFFU);
                    (*pass_a_ram)[cell_address + 1U] = 0U;
                    if (x < 20 && y < 12) {
                        for (int sub_y = 0; sub_y < 2; ++sub_y) {
                            for (int sub_x = 0; sub_x < 2; ++sub_x) {
                                const int screen_index = (y * 2 + sub_y) * 40 + (x * 2 + sub_x);
                                (*pass_a_ram)[static_cast<size_t>(0x0400 + screen_index)] = static_cast<uint8_t>(
                                    State::formulaTileCharIndex(linear_2x2, static_cast<int>(tile_id), sub_x, sub_y, 256));
                            }
                        }
                    }
                }
            }
            const vchar64::Result<std::shared_ptr<const ViceSnapshot>> pass_a_snapshot_result
                = ViceSnapshot::fromRawMemory(
                    { *pass_a_ram },
                    pass_a_color_ram,
                    pass_a_vic_registers,
                    /*cia2Ora=*/0x03U,
                    /*isC128=*/false,
                    QStringLiteral("SynthPassA16BitLE"));
            QVERIFY2(pass_a_snapshot_result.isOk(), qPrintable(pass_a_snapshot_result.errorMessage()));

            const ViceAnalysisResult pass_a = AnalyzeViceSnapshot(*pass_a_snapshot_result.value(), /*ramBank=*/0);
            const auto live_16_it = std::find_if(
                pass_a.mapDiscoveries.begin(),
                pass_a.mapDiscoveries.end(),
                [](const MapDiscovery& map_discovery) {
                    return map_discovery.address == uint16_t { 0x6000U }
                    && map_discovery.width == kPassAMapWidth
                        && map_discovery.height == kPassAMapHeight
                        && map_discovery.matchedLiveScreen
                        && map_discovery.is16BitLE;
                });
            QVERIFY2(live_16_it != pass_a.mapDiscoveries.end(), "Expected Pass-A 8-bit -> 16-bit LE fallback hit at $6000");

            const auto scene_16_it = std::find_if(
                pass_a.scenes.begin(),
                pass_a.scenes.end(),
                [](const ViceSceneDiscovery& scene) {
                    return scene.hasCustomMap
                        && scene.recipe.config.mapRamAddress == kPassAMapAddress
                        && scene.recipe.config.map16BitLE;
                });
            QVERIFY2(scene_16_it != pass_a.scenes.end(), "Expected SynthesizeSceneBundles to propagate map16BitLE == true");
        }
    }

    // TC-12: 1x1 kTileTable Indirection Map (non-identity chars >= tileCount,
    // per-tile Color RAM disambiguation, and 16-bit LE tileCount > 256).
    {
        // 12a: 8-bit 1x1 kTileTable (32 tiles) with remapped chars >= 0x80 and
        // aliased tiles {30, 31} sharing char 0xC0 disambiguated via Color RAM.
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0xFFU);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x01U);

        for (int i = 0; i < 2048; ++i) {
            (*ram)[static_cast<size_t>(0x2000 + i)] = static_cast<uint8_t>((i * 19 + 5) & 0xFF);
        }

        constexpr int kTileTableAddress = 0x3000;
        constexpr int kTileColorsAddress = 0x3800;
        constexpr int kTileCount = 32;
        for (int tile_id = 0; tile_id < kTileCount; ++tile_id) {
            const uint8_t char_index = (tile_id >= 30) ? uint8_t { 0xC0U } : static_cast<uint8_t>(0x80 + tile_id);
            (*ram)[static_cast<size_t>(kTileTableAddress + tile_id)] = char_index;
            uint8_t color = static_cast<uint8_t>(1 + (tile_id % 14));
            if (tile_id == 30) {
                color = 2U;
            } else if (tile_id == 31) {
                color = 7U;
            }
            (*ram)[static_cast<size_t>(kTileColorsAddress + tile_id)] = color;
        }

        constexpr int kMapAddress = 0x6000;
        constexpr int kDecoyAddress = 0x8000;
        constexpr int kMapWidth = 48;
        constexpr int kMapHeight = 30;
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                const uint32_t cell_hash = (static_cast<uint32_t>(x) * 2654435761U)
                    ^ (static_cast<uint32_t>(y) * 2246822519U);
                uint8_t tile_id = 0U;
                if ((cell_hash % 5U) < 2U) {
                    tile_id = static_cast<uint8_t>(1U + ((cell_hash >> 3U) % 29U));
                } else {
                    tile_id = (((cell_hash >> 8U) & 1U) == 0U) ? uint8_t { 30U } : uint8_t { 31U };
                }
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)] = tile_id;
                // Decoy swaps aliased tiles 30 <-> 31 (only 40% match after Color RAM narrowing).
                uint8_t decoy_tile_id = tile_id;
                if (tile_id == 30U) {
                    decoy_tile_id = 31U;
                } else if (tile_id == 31U) {
                    decoy_tile_id = 30U;
                }
                (*ram)[static_cast<size_t>(kDecoyAddress + y * kMapWidth + x)] = decoy_tile_id;
            }
        }

        constexpr int kCameraX = 4;
        constexpr int kCameraY = 3;
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const uint8_t tile_id = (*ram)[static_cast<size_t>(kMapAddress + (kCameraY + y) * kMapWidth + (kCameraX + x))];
                const size_t screen_index = static_cast<size_t>(y * 40 + x);
                (*ram)[0x0400U + screen_index] = (*ram)[static_cast<size_t>(kTileTableAddress + tile_id)];
                color_ram[screen_index] = (*ram)[static_cast<size_t>(kTileColorsAddress + tile_id)];
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        config.tileOrCharColorRamAddress = kTileColorsAddress;
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = kTileTableAddress;
        config.tileSize = QSize(1, 1);
        config.tileCount = kTileCount;
        config.tileLayout = ViceTileLayout::kInterleavedRowMajor;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(!discoveries.empty());
        QCOMPARE(discoveries[0].address, uint16_t { kMapAddress });
        QCOMPARE(discoveries[0].width, kMapWidth);
        QCOMPARE(discoveries[0].height, kMapHeight);
        QCOMPARE(discoveries[0].byteLength, kMapWidth * kMapHeight);
        QCOMPARE(discoveries[0].suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(discoveries[0].matchedLiveScreen);
        QVERIFY(!discoveries[0].is16BitLE);
        QCOMPARE(discoveries[0].screenMatchRatio, 1.0);
        for (const MapDiscovery& map_discovery : discoveries) {
            QVERIFY2(
                map_discovery.address != uint16_t { kDecoyAddress },
                qPrintable(QStringLiteral("Unexpected decoy at $%1 (%2x%3) ratio=%4 layout=%5")
                        .arg(map_discovery.address, 4, 16, QLatin1Char('0'))
                        .arg(map_discovery.width)
                        .arg(map_discovery.height)
                        .arg(map_discovery.screenMatchRatio)
                        .arg(static_cast<int>(map_discovery.suggestedLayout))));
        }

        // 12b: 16-bit LE 1x1 kTileTable with tileCount = 300 (> 256) using tile IDs 260..299.
        auto ram_16bit = std::make_unique<std::array<uint8_t, 65536>>();
        ram_16bit->fill(0xFFU);
        std::array<uint8_t, 1024> color_ram_16bit { };
        color_ram_16bit.fill(0x0EU);
        for (int i = 0; i < 2048; ++i) {
            (*ram_16bit)[static_cast<size_t>(0x2000 + i)] = static_cast<uint8_t>((i * 23 + 3) & 0xFF);
        }
        constexpr int kTileCount16 = 300;
        for (int tile_id = 0; tile_id < kTileCount16; ++tile_id) {
            // Map tile IDs 0..259 to chars 0x00..0x9F (repeating) and 260..299 uniquely to 0xA0..0xC7.
            const uint8_t char_index = (tile_id >= 260)
                ? static_cast<uint8_t>(0xA0 + (tile_id - 260))
                : static_cast<uint8_t>(tile_id % 0xA0);
            (*ram_16bit)[static_cast<size_t>(kTileTableAddress + tile_id)] = char_index;
        }
        constexpr int kMap16Address = 0x7000;
        constexpr int kMap16Width = 44;
        constexpr int kMap16Height = 28;
        for (int y = 0; y < kMap16Height; ++y) {
            for (int x = 0; x < kMap16Width; ++x) {
                const uint16_t tile_id = static_cast<uint16_t>(260 + ((x * 7 + y * 13) % 40));
                const size_t dest_address = static_cast<size_t>(kMap16Address + (y * kMap16Width + x) * 2);
                (*ram_16bit)[dest_address] = static_cast<uint8_t>(tile_id & 0xFFU);
                (*ram_16bit)[dest_address + 1U] = static_cast<uint8_t>((tile_id >> 8U) & 0xFFU);
            }
        }
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const size_t source_address = static_cast<size_t>(kMap16Address + ((y + 1) * kMap16Width + (x + 2)) * 2);
                const uint16_t tile_id
                    = static_cast<uint16_t>((*ram_16bit)[source_address] | (static_cast<uint16_t>((*ram_16bit)[source_address + 1U]) << 8U));
                (*ram_16bit)[static_cast<size_t>(0x0400 + y * 40 + x)] = (*ram_16bit)[static_cast<size_t>(kTileTableAddress + tile_id)];
            }
        }

        ViceRipConfig config_16bit;
        config_16bit.charsetOrBitmapAddress = 0x2000U;
        config_16bit.screenRamAddress = 0x0400U;
        config_16bit.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config_16bit.tilesetMode = ViceTilesetMode::kTileTable;
        config_16bit.tileTableAddress = kTileTableAddress;
        config_16bit.tileSize = QSize(1, 1);
        config_16bit.tileCount = kTileCount16;
        config_16bit.tileLayout = ViceTileLayout::kInterleavedRowMajor;

        const std::vector<MapDiscovery> discoveries_16bit = FindMapsMatchingLiveScreen(
            ram_16bit->data(),
            color_ram_16bit.data(),
            config_16bit,
            { });
        QVERIFY(!discoveries_16bit.empty());
        QCOMPARE(discoveries_16bit[0].address, uint16_t { kMap16Address });
        QCOMPARE(discoveries_16bit[0].width, kMap16Width);
        QCOMPARE(discoveries_16bit[0].height, kMap16Height);
        QCOMPARE(discoveries_16bit[0].byteLength, kMap16Width * kMap16Height * 2);
        QCOMPARE(discoveries_16bit[0].suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(discoveries_16bit[0].matchedLiveScreen);
        QVERIFY(discoveries_16bit[0].is16BitLE);
        QCOMPARE(discoveries_16bit[0].screenMatchRatio, 1.0);
    }
}

void TestViceStudio::testScreenAnchoredMapDiscoveryEcmAnimatedAndAliasControls()
{
    using vchar64::vice::DetectLiveScreenTilesets;
    using vchar64::vice::EffectiveMaxTilesForConfig;
    using vchar64::vice::FindMapsMatchingLiveScreen;
    using vchar64::vice::LiveScreenTilesetOutput;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ReverseMapSearch;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetMode;

    // TC-05: Synthetic ECM 1x1 Raw-vs-Masked, Screen Self-Match Exclusion,
    // Zero-Gap Guard, and EffectiveMaxTilesForConfig ECM parity.
    {
        // 5a: Bare 6-bit ECM 1x1 map at $5000 (48x30) surrounded by zero padding.
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);

        constexpr int kMapAddress = 0x5000;
        constexpr int kMapWidth = 48;
        constexpr int kMapHeight = 30;
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)]
                    = static_cast<uint8_t>(1 + ((x * 5 + y * 11) % 63));
            }
        }
        // Copy (camX = 4, camY = 2) to Screen RAM $0400 with ECM BG bits 6..7 set.
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const uint8_t bare = (*ram)[static_cast<size_t>(kMapAddress + (y + 2) * kMapWidth + (x + 4))];
                const uint8_t bg_bits = static_cast<uint8_t>(((x + y) & 3) << 6);
                (*ram)[static_cast<size_t>(0x0400 + y * 40 + x)] = static_cast<uint8_t>(bare | bg_bits);
            }
        }

        ViceRipConfig ecm_config;
        ecm_config.charsetOrBitmapAddress = 0x2000U;
        ecm_config.screenRamAddress = 0x0400U;
        ecm_config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        ecm_config.tilesetMode = ViceTilesetMode::kStandard1x1;

        const std::vector<MapDiscovery> bare_discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            ecm_config,
            { });
        QVERIFY(!bare_discoveries.empty());
        for (const MapDiscovery& map_discovery : bare_discoveries) {
            QVERIFY(map_discovery.address != 0x0400U);
        }
        QCOMPARE(bare_discoveries[0].address, uint16_t { 0x5000U });
        QCOMPARE(bare_discoveries[0].width, kMapWidth);
        QCOMPARE(bare_discoveries[0].height, kMapHeight);
        QCOMPARE(bare_discoveries[0].byteLength, kMapWidth * kMapHeight);
        QCOMPARE(bare_discoveries[0].suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(bare_discoveries[0].matchedLiveScreen);
        QVERIFY(!bare_discoveries[0].is16BitLE);
        QCOMPARE(bare_discoveries[0].screenMatchRatio, 1.0);

        // 5b: Raw 8-bit ECM 1x1 map (BG selectors stored in map at $5000) beats
        // bare-6-bit-only decoy at $7000 via raw pass before & 0x3F fallback.
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                const uint8_t bare = (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)];
                (*ram)[static_cast<size_t>(0x7000 + y * kMapWidth + x)] = bare;
                const uint8_t bg_bits = static_cast<uint8_t>((((x - 4) + (y - 2)) & 3) << 6);
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)] = static_cast<uint8_t>(bare | bg_bits);
            }
        }
        const std::vector<MapDiscovery> raw_discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            ecm_config,
            { });
        QVERIFY(!raw_discoveries.empty());
        QCOMPARE(raw_discoveries[0].address, uint16_t { 0x5000U });
        QCOMPARE(raw_discoveries[0].width, kMapWidth);
        QCOMPARE(raw_discoveries[0].height, kMapHeight);
        QCOMPARE(raw_discoveries[0].screenMatchRatio, 1.0);

        // 5c: EffectiveMaxTilesForConfig ECM parity.
        ViceRipConfig formula_ecm;
        formula_ecm.tilesetMode = ViceTilesetMode::kFormulaic;
        formula_ecm.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
        formula_ecm.tileSize = QSize(2, 2);
        formula_ecm.tileInterleaved = 1;
        formula_ecm.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(EffectiveMaxTilesForConfig(formula_ecm), 16);

        formula_ecm.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        QCOMPARE(EffectiveMaxTilesForConfig(formula_ecm), 64);

        QCOMPARE(EffectiveMaxTilesForConfig(ecm_config), 256);
    }

    // TC-06: Synthetic Animated Tiles & Moving Hero (~58% Partial-Tier +
    // Gapped Anchors + Dominant-Sky Rejection + Aliased Blank Rejection).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);

        constexpr int kMapAddress = 0x6800;
        constexpr int kDecoyAddress = 0x9000;
        constexpr int kMapWidth = 24;
        constexpr int kMapHeight = 20;
        for (int i = 0; i < 32; ++i) {
            (*ram)[static_cast<size_t>(kMapAddress - 32 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kMapAddress + kMapWidth * kMapHeight + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kDecoyAddress - 32 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kDecoyAddress + kMapWidth * kMapHeight + i)] = 0xFFU;
        }

        // Fill $6800 with ~35% dominant sky (tile 1) and ~65% diverse terrain (2..25).
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                const bool is_sky = (y < 7) || ((x + y) % 5 == 0);
                const uint8_t tile_id = is_sky
                    ? uint8_t { 1U }
                    : static_cast<uint8_t>(2 + ((x * 5 + y * 7) % 24));
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)] = tile_id;
                // Decoy at $9000 matches dominant sky tile 1 everywhere sky appears,
                // and mismatches every non-dominant cell (tile 45).
                (*ram)[static_cast<size_t>(kDecoyAddress + y * kMapWidth + x)] = is_sky ? uint8_t { 1U } : uint8_t { 45U };
            }
        }

        // Render viewport (camX = 2, camY = 4) (20x12 full tiles) onto $0400,
        // mutating 42% of cells (every (tile_row + tile_col) % 3 == 0 plus extra cells)
        // to break every 3-cell contiguous horizontal & vertical run.
        const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        constexpr int kCameraX = 2;
        constexpr int kCameraY = 4;
        int mutated_count = 0;
        for (int tile_row = 0; tile_row < 12; ++tile_row) {
            for (int tile_col = 0; tile_col < 20; ++tile_col) {
                uint8_t tile_id
                    = (*ram)[static_cast<size_t>(kMapAddress + (kCameraY + tile_row) * kMapWidth + (kCameraX + tile_col))];
                const bool mutate = (((tile_row + tile_col) % 3) == 0)
                    || ((((tile_row * 20 + tile_col) % 11) == 1) && mutated_count < 101);
                if (mutate) {
                    tile_id = static_cast<uint8_t>(26 + ((tile_row * 7 + tile_col * 3) % 10));
                    ++mutated_count;
                }
                for (int sub_y = 0; sub_y < 2; ++sub_y) {
                    for (int sub_x = 0; sub_x < 2; ++sub_x) {
                        const int screen_index = (tile_row * 2 + sub_y) * 40 + (tile_col * 2 + sub_x);
                        (*ram)[static_cast<size_t>(0x0400 + screen_index)] = static_cast<uint8_t>(
                            State::formulaTileCharIndex(linear_2x2, tile_id, sub_x, sub_y, 256));
                    }
                }
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.tilesetMode = ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
        config.tileSize = QSize(2, 2);
        config.tileInterleaved = 1;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(!discoveries.empty());
        QCOMPARE(discoveries[0].address, uint16_t { 0x6800U });
        QCOMPARE(discoveries[0].width, kMapWidth);
        QCOMPARE(discoveries[0].height, kMapHeight);
        QCOMPARE(discoveries[0].suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(discoveries[0].matchedLiveScreen);
        QVERIFY(discoveries[0].screenMatchRatio >= 0.50 && discoveries[0].screenMatchRatio < 0.65);
        for (const MapDiscovery& map_discovery : discoveries) {
            QVERIFY(map_discovery.address != uint16_t { 0x9000U });
        }

        // Second decoy: aliased blank tiles {0, 1} sharing identical 4 chars
        // must count as 1 visual equivalence class and be rejected.
        auto alias_ram = std::make_unique<std::array<uint8_t, 65536>>();
        alias_ram->fill(0U);
        for (int tile_index = 0; tile_index < 16; ++tile_index) {
            for (int sub_offset = 0; sub_offset < 4; ++sub_offset) {
                (*alias_ram)[static_cast<size_t>(0x3000 + tile_index * 4 + sub_offset)] = (tile_index <= 1)
                    ? uint8_t { 0x20U }
                    : static_cast<uint8_t>(0x40 + tile_index * 4 + sub_offset);
            }
        }
        // Screen filled 100% with blank space char 0x20 (matches aliased {0, 1}).
        for (int i = 0; i < 1000; ++i) {
            (*alias_ram)[static_cast<size_t>(0x0400 + i)] = 0x20U;
        }
        // RAM region alternating 0 and 1 (70%+ match if aliases weren't collapsed).
        for (int i = 0; i < 1024; ++i) {
            (*alias_ram)[static_cast<size_t>(0x6000 + i)] = static_cast<uint8_t>(i & 1);
        }
        ViceRipConfig alias_config;
        alias_config.charsetOrBitmapAddress = 0x2000U;
        alias_config.screenRamAddress = 0x0400U;
        alias_config.tilesetMode = ViceTilesetMode::kTileTable;
        alias_config.tileTableAddress = 0x3000U;
        alias_config.tileSize = QSize(2, 2);
        alias_config.tileCount = 16;
        alias_config.tileLayout = ViceTileLayout::kInterleavedRowMajor;
        const std::vector<MapDiscovery> alias_discoveries = FindMapsMatchingLiveScreen(
            alias_ram->data(),
            color_ram.data(),
            alias_config,
            { });
        QVERIFY(alias_discoveries.empty());
    }

    // TC-08: 1x1 Double-Buffer Screen Mirror -4.0 Penalty.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0FU);

        constexpr int kWorldAddress = 0x4000;
        constexpr int kWorldWidth = 60;
        constexpr int kWorldHeight = 35;
        for (int y = 0; y < kWorldHeight; ++y) {
            for (int x = 0; x < kWorldWidth; ++x) {
                (*ram)[static_cast<size_t>(kWorldAddress + y * kWorldWidth + x)]
                    = static_cast<uint8_t>(1 + ((x * 7 + y * 13) % 120));
            }
        }
        // Copy (camX = 8, camY = 4) into both Screen RAM ($0400) and double-buffer ($2000).
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const uint8_t char_index = (*ram)[static_cast<size_t>(kWorldAddress + (y + 4) * kWorldWidth + (x + 8))];
                (*ram)[static_cast<size_t>(0x0400 + y * 40 + x)] = char_index;
                (*ram)[static_cast<size_t>(0x2000 + y * 40 + x)] = char_index;
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x1000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.tilesetMode = ViceTilesetMode::kStandard1x1;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(!discoveries.empty());
        QCOMPARE(discoveries[0].address, uint16_t { 0x4000U });
        QCOMPARE(discoveries[0].width, kWorldWidth);
        QCOMPARE(discoveries[0].height, kWorldHeight);
        for (const MapDiscovery& map_discovery : discoveries) {
            if (map_discovery.address == 0x2000U) {
                QVERIFY(discoveries[0].score > map_discovery.score);
            }
        }
    }

    // TC-13: Pass-A DetectLiveScreenTilesets on ECM 2x2 Formulaic screen with
    // non-zero background color selector bits (6..7) set, plus
    // `ReverseMapSearch::kDisabled` skip behavior.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0xFFU);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);

        for (int i = 0; i < 2048; ++i) {
            (*ram)[static_cast<size_t>(0x2000 + i)] = static_cast<uint8_t>((i * 29 + 7) & 0xFF);
        }

        constexpr int kMapAddress = 0x6000;
        constexpr int kMapWidth = 32;
        constexpr int kMapHeight = 18;
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                const uint32_t cell_hash = (static_cast<uint32_t>(x) * 2654435761U)
                    ^ (static_cast<uint32_t>(y) * 2246822519U);
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)]
                    = static_cast<uint8_t>(1U + ((cell_hash >> 4U) % 15U));
            }
        }

        const State::TileProperties ecm_linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        constexpr int kCameraX = 6;
        constexpr int kCameraY = 3;
        bool all_chars_in_ecm_range = true;
        for (int tile_row = 0; tile_row < 12; ++tile_row) {
            for (int tile_col = 0; tile_col < 20; ++tile_col) {
                const uint8_t tile_id
                    = (*ram)[static_cast<size_t>(kMapAddress + (kCameraY + tile_row) * kMapWidth + (kCameraX + tile_col))];
                for (int sub_y = 0; sub_y < 2; ++sub_y) {
                    for (int sub_x = 0; sub_x < 2; ++sub_x) {
                        const int char_index
                            = State::formulaTileCharIndex(ecm_linear_2x2, tile_id, sub_x, sub_y, State::ECM_CHAR_COUNT);
                        if (char_index < 0 || char_index >= State::ECM_CHAR_COUNT) {
                            all_chars_in_ecm_range = false;
                            continue;
                        }
                        // Vary non-zero ECM background selector bits (6..7) across
                        // sub-chars inside each 2x2 block so unmasked reads fail.
                        const uint8_t bg_bits
                            = static_cast<uint8_t>((1 + ((tile_row + tile_col + sub_y * 2 + sub_x) % 3)) << 6U);
                        const int screen_index = (tile_row * 2 + sub_y) * 40 + (tile_col * 2 + sub_x);
                        (*ram)[static_cast<size_t>(0x0400 + screen_index)]
                            = static_cast<uint8_t>(static_cast<uint8_t>(char_index) | bg_bits);
                    }
                }
            }
        }
        QVERIFY(all_chars_in_ecm_range);

        const std::vector<std::pair<int, int>> excludes {
            { 0x2000, State::CHAR_BUFFER_SIZE },
        };
        const LiveScreenTilesetOutput ecm_pass_a = DetectLiveScreenTilesets(
            ram->data(),
            color_ram.data(),
            0x0400U,
            0x2000U,
            excludes,
            /*cancel_flag=*/nullptr,
            static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
        QVERIFY(!ecm_pass_a.canceled);
        QCOMPARE(ecm_pass_a.tilesets.size(), size_t { 1U });
        QCOMPARE(ecm_pass_a.tilesets[0].sourceKind, TilesetSourceKind::kFormulaicCharset);
        QCOMPARE(ecm_pass_a.tilesets[0].tileSize, QSize(2, 2));
        QCOMPARE(ecm_pass_a.tilesets[0].tileCount, 16);
        QCOMPARE(ecm_pass_a.tilesets[0].formulaicLayoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(ecm_pass_a.tilesets[0].tileInterleaved, 1);
        QVERIFY(!ecm_pass_a.reverseLookupMaps.empty());
        QCOMPARE(ecm_pass_a.reverseLookupMaps[0].address, uint16_t { kMapAddress });
        QCOMPARE(ecm_pass_a.reverseLookupMaps[0].width, kMapWidth);
        QCOMPARE(ecm_pass_a.reverseLookupMaps[0].height, kMapHeight);
        QCOMPARE(ecm_pass_a.reverseLookupMaps[0].suggestedLayout, ViceMapLayout::kRowMajor);
        QVERIFY(ecm_pass_a.reverseLookupMaps[0].matchedLiveScreen);
        QVERIFY(!ecm_pass_a.reverseLookupMaps[0].is16BitLE);
        QCOMPARE(ecm_pass_a.reverseLookupMaps[0].screenMatchRatio, 1.0);

        // Passing `ReverseMapSearch::kDisabled` skips reverse map discovery while
        // still detecting the ECM 2x2 Formulaic tileset.
        const LiveScreenTilesetOutput ecm_tilesets_only = DetectLiveScreenTilesets(
            ram->data(),
            color_ram.data(),
            0x0400U,
            0x2000U,
            excludes,
            /*cancel_flag=*/nullptr,
            static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR),
            ReverseMapSearch::kDisabled);
        QVERIFY(!ecm_tilesets_only.canceled);
        QCOMPARE(ecm_tilesets_only.tilesets.size(), size_t { 1U });
        QCOMPARE(ecm_tilesets_only.tilesets[0].tileCount, 16);
        QVERIFY(ecm_tilesets_only.reverseLookupMaps.empty());
    }
}

void TestViceStudio::testScreenAnchoredMapDiscoveryBoundsAndCancellation()
{
    using vchar64::vice::CollectBaselineCodeRanges;
    using vchar64::vice::FindMapsMatchingLiveScreen;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ScanViceMapDiscoveries;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetMode;

    // TC-07: Unaligned Charset $FC00 ASan Safety (Stage 5 RipCharsetBytes guard).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0FU);
        for (int i = 0; i < 1024; ++i) {
            (*ram)[static_cast<size_t>(0xFC00 + i)] = static_cast<uint8_t>((i * 17 + 3) & 0xFF);
        }

        constexpr int kMapAddress = 0x6000;
        constexpr int kMapWidth = 32;
        constexpr int kMapHeight = 16;
        for (int i = 0; i < 32; ++i) {
            (*ram)[static_cast<size_t>(kMapAddress - 32 + i)] = 0xFFU;
            (*ram)[static_cast<size_t>(kMapAddress + kMapWidth * kMapHeight + i)] = 0xFFU;
        }
        for (int y = 0; y < kMapHeight; ++y) {
            for (int x = 0; x < kMapWidth; ++x) {
                (*ram)[static_cast<size_t>(kMapAddress + y * kMapWidth + x)]
                    = static_cast<uint8_t>(1 + ((x * 3 + y * 7) % 24));
            }
        }
        const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        for (int tile_row = 0; tile_row < 12; ++tile_row) {
            for (int tile_col = 0; tile_col < 20; ++tile_col) {
                const uint8_t tile_id
                    = (*ram)[static_cast<size_t>(kMapAddress + (tile_row + 2) * kMapWidth + (tile_col + 5))];
                for (int sub_y = 0; sub_y < 2; ++sub_y) {
                    for (int sub_x = 0; sub_x < 2; ++sub_x) {
                        (*ram)[static_cast<size_t>(0x0400 + (tile_row * 2 + sub_y) * 40 + (tile_col * 2 + sub_x))]
                            = static_cast<uint8_t>(State::formulaTileCharIndex(linear_2x2, tile_id, sub_x, sub_y, 256));
                    }
                }
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0xFC00U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        config.tilesetMode = ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
        config.tileSize = QSize(2, 2);
        config.tileInterleaved = 1;

        const std::vector<MapDiscovery> discoveries = FindMapsMatchingLiveScreen(
            ram->data(),
            color_ram.data(),
            config,
            { });
        QVERIFY(!discoveries.empty());
        QCOMPARE(discoveries[0].address, uint16_t { 0x6000U });
        QCOMPARE(discoveries[0].width, kMapWidth);
        QCOMPARE(discoveries[0].height, kMapHeight);
        QCOMPARE(discoveries[0].suggestedLayout, ViceMapLayout::kRowMajor);
    }

    // TC-10: Cooperative Cancellation & Boundary Guards.
    {
        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result
            = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo-game.vsf")));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0xD000U;
        config.screenRamAddress = 0x4000U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = 0xEF00U;
        config.tileSize = QSize(8, 8);
        config.tileCount = 67;
        config.tileLayout = ViceTileLayout::kInterleavedRowMajorFlipY;

        std::atomic<bool> cancel_flag { true };
        const std::vector<MapDiscovery> canceled_direct = FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            config,
            { },
            &cancel_flag);
        QVERIFY(canceled_direct.empty());

        const ViceMapScanResult canceled_pass_b = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/66,
            ViceMapLayout::kRowMajor,
            { },
            &cancel_flag,
            /*maxCandidates=*/12,
            &config);
        QVERIFY(canceled_pass_b.wasCanceled);
        QVERIFY(canceled_pass_b.mapDiscoveries.empty());

        // Null guards.
        QVERIFY(FindMapsMatchingLiveScreen(nullptr, nullptr, config, { }).empty());
        QVERIFY(CollectBaselineCodeRanges(nullptr).empty());

        // pictureRipMode == true skips FindMapsMatchingLiveScreen cleanly.
        ViceRipConfig bitmap_config = config;
        bitmap_config.pictureRipMode = true;
        QVERIFY(FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            bitmap_config,
            { })
                .empty());
        const ViceMapScanResult bitmap_scan = ScanViceMapDiscoveries(
            *snapshot_result.value(),
            /*ramBank=*/0,
            /*maxTileIndex=*/66,
            ViceMapLayout::kRowMajor,
            { },
            /*cancelFlag=*/nullptr,
            /*maxCandidates=*/4,
            &bitmap_config);
        QVERIFY(!bitmap_scan.wasCanceled);
        for (const MapDiscovery& map_discovery : bitmap_scan.mapDiscoveries) {
            QVERIFY(!map_discovery.matchedLiveScreen);
        }

        // Out-of-bounds tileSize (0x0, 17x17, and MAX_TILE_WIDTH+1 x MAX_TILE_HEIGHT+1)
        // returns empty safely without UB or divide-by-zero.
        ViceRipConfig zero_tile_config = config;
        zero_tile_config.tileSize = QSize(0, 0);
        QVERIFY(FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            zero_tile_config,
            { })
                .empty());

        ViceRipConfig huge_tile_config = config;
        huge_tile_config.tileSize = QSize(17, 17);
        QVERIFY(FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            huge_tile_config,
            { })
                .empty());

        ViceRipConfig over_max_tile_config = config;
        over_max_tile_config.tileSize = QSize(State::MAX_TILE_WIDTH + 1, State::MAX_TILE_HEIGHT + 1);
        QVERIFY(FindMapsMatchingLiveScreen(
            snapshot_result.value()->ramBankData(0),
            snapshot_result.value()->colorRam().data(),
            over_max_tile_config,
            { })
                .empty());
    }

    // TC-11: Near-$0000/$0400 Partial Viewport Match (viewport_origin_addr < 0)
    // ASan+UBSan Regression (both Row-Major and Column-Major).
    {
        const State::TileProperties linear_2x2 { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 };
        const auto tile_at = [](int row, int col) -> uint8_t {
            // Non-linear hash avoids periodic self-similarity across shifted rows/columns.
            return static_cast<uint8_t>(1 + ((row * 17 + col * 31 + row * col * 7 + (row * row) * 3) % 59));
        };

        const auto run_near_zero_case = [&](bool is_column_major) -> std::vector<MapDiscovery> {
            auto ram = std::make_unique<std::array<uint8_t, 65536>>();
            ram->fill(0xFFU);
            std::array<uint8_t, 1024> color_ram { };
            color_ram.fill(0x0EU);

            // Populate non-empty charset at $D000 so CharsetSeamLuts has active edges.
            for (int i = 0; i < 2048; ++i) {
                (*ram)[static_cast<size_t>(0xD000 + i)] = static_cast<uint8_t>((i * 13 + 7) & 0xFF);
            }

            // Render 20x12 tiles onto live Screen RAM at $E000 (leaving $0400..$1FFF unexcluded).
            for (int tile_row = 0; tile_row < 12; ++tile_row) {
                for (int tile_col = 0; tile_col < 20; ++tile_col) {
                    const uint8_t tile_id = tile_at(tile_row, tile_col);
                    for (int sub_y = 0; sub_y < 2; ++sub_y) {
                        for (int sub_x = 0; sub_x < 2; ++sub_x) {
                            const int screen_index = (tile_row * 2 + sub_y) * 40 + (tile_col * 2 + sub_x);
                            (*ram)[static_cast<size_t>(0xE000 + screen_index)] = static_cast<uint8_t>(
                                State::formulaTileCharIndex(linear_2x2, tile_id, sub_x, sub_y, 256));
                        }
                    }
                }
            }

            // Plant a partial viewport matching origin = -2, stride = 512:
            // Row-Major: (r=0,c=2)->$0000, (r=1,c=0)->$01FE, (r=2,c=2)->$0400, (r=3,c=0)->$05FE.
            // Col-Major: (c=0,r=2)->$0000, (c=1,r=0)->$01FE, (c=2,r=2)->$0400, (c=3,r=0)->$05FE.
            // Even with cell_addr >= $0400, rows/cols >= 2 match >80% of cells and yield
            // low_ram_strip_base = $03FE < $0400, exercising Stage 5's early guard cleanly.
            constexpr int kOrigin = -2;
            constexpr int kStride = 512;
            for (int tile_row = 0; tile_row < 12; ++tile_row) {
                for (int tile_col = 0; tile_col < 20; ++tile_col) {
                    const int cell_address = is_column_major
                        ? (kOrigin + tile_col * kStride + tile_row)
                        : (kOrigin + tile_row * kStride + tile_col);
                    if (cell_address >= 0 && cell_address < 65536) {
                        (*ram)[static_cast<size_t>(cell_address)] = tile_at(tile_row, tile_col);
                    }
                }
            }

            ViceRipConfig config;
            config.charsetOrBitmapAddress = 0xD000U;
            config.screenRamAddress = 0xE000U;
            config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
            config.tilesetMode = ViceTilesetMode::kFormulaic;
            config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
            config.tileSize = QSize(2, 2);
            config.tileInterleaved = 1;

            return FindMapsMatchingLiveScreen(
                ram->data(),
                color_ram.data(),
                config,
                { });
        };

        const auto format_unexpected_hit = [](const std::vector<MapDiscovery>& hits) -> QString {
            if (hits.empty()) {
                return QString();
            }
            return QStringLiteral("Unexpected hit at $%1 (%2x%3) ratio=%4")
                .arg(hits[0].address, 4, 16, QLatin1Char('0'))
                .arg(hits[0].width)
                .arg(hits[0].height)
                .arg(hits[0].screenMatchRatio);
        };

        const std::vector<MapDiscovery> row_major_hits = run_near_zero_case(/*is_column_major=*/false);
        QVERIFY2(row_major_hits.empty(), qPrintable(format_unexpected_hit(row_major_hits)));

        const std::vector<MapDiscovery> column_major_hits = run_near_zero_case(/*is_column_major=*/true);
        QVERIFY2(column_major_hits.empty(), qPrintable(format_unexpected_hit(column_major_hits)));
    }
}

void TestViceStudio::testEcmFinalizeMapCellClampAndApplyTilesetDiscovery()
{
    using vchar64::vice::ApplyTilesetDiscoveryToConfig;
    using vchar64::vice::TilesetDiscovery;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTileLayout;
    using vchar64::vice::ViceTilesetMode;

    // 1. ViceRipSession::buildFinalizedNewProjectState on an ECM snapshot with
    //    importMap = true and importTileset = false drops the 300-tile 2x2
    //    Arbitrary tileset back to 1x1 Formulaic (maxTiles() == 256 in ECM so
    //    all 4 background banks x 64 glyphs stay addressable) and clamps every
    //    cell >= result_state->maxTiles() to 0 in both uncropped and cropped paths.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        for (size_t i = 0U; i < static_cast<size_t>(State::CHAR_BUFFER_SIZE); ++i) {
            (*ram)[0x2000U + i] = static_cast<uint8_t>((i * 7U + 3U) & 0xFFU);
        }

        constexpr uint16_t kTileTableAddress = 0x3000U;
        constexpr int kTileCount = 300;
        for (int tile_id = 0; tile_id < kTileCount; ++tile_id) {
            for (int sub_offset = 0; sub_offset < 4; ++sub_offset) {
                (*ram)[kTileTableAddress + static_cast<size_t>(tile_id * 4 + sub_offset)]
                    = static_cast<uint8_t>((tile_id + sub_offset) & 0x3F);
            }
        }

        // 8x4 16-bit LE custom map at $5000 mixing valid 1x1 ECM screen codes
        // (0x10 = bank 0, 0x45 = bank 1, 0xC3 = bank 3) with out-of-range
        // arbitrary tile IDs (>= 256: 260 and 299).
        constexpr int32_t kMapAddress = 0x5000;
        constexpr std::array<uint16_t, 5> kCellPattern { 0x10U, 0x45U, 0xC3U, 260U, 299U };
        for (size_t cell = 0U; cell < 32U; ++cell) {
            const uint16_t tile_id = kCellPattern[cell % kCellPattern.size()];
            const size_t dest_address = static_cast<size_t>(kMapAddress) + cell * 2U;
            (*ram)[dest_address] = static_cast<uint8_t>(tile_id & 0xFFU);
            (*ram)[dest_address + 1U] = static_cast<uint8_t>((tile_id >> 8U) & 0xFFU);
        }

        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);
        std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters();
        vic_registers[0x11] = 0x5BU; // ECM bit 6 set, BMM bit 5 clear.

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snapshot_result = ViceSnapshot::fromRawMemory(
            { *ram },
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("EcmFinalizeClampTest"));
        QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));

        ViceRipSession session;
        session.setSnapshot(snapshot_result.value());
        ViceRipConfig config;
        config.charsetOrBitmapAddress = 0x2000U;
        config.screenRamAddress = 0x0400U;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        config.tilesetMode = ViceTilesetMode::kTileTable;
        config.tileTableAddress = kTileTableAddress;
        config.tileSize = QSize(2, 2);
        config.tileCount = kTileCount;
        config.mapRamAddress = kMapAddress;
        config.mapSize = QSize(8, 4);
        config.map16BitLE = true;
        session.setConfig(config);
        QVERIFY(session.syncDirtyStages() != 0U);
        QVERIFY(session.previewState() != nullptr);
        QCOMPARE(session.previewState()->characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(session.previewState()->maxTiles(), kTileCount);
        QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(3, 0)), 260);
        QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(4, 0)), 299);

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = false;
        selection.importMap = true;
        selection.importVicColors = true;

        // Uncropped path.
        {
            const vchar64::Result<std::unique_ptr<State>> finalized_result
                = session.buildFinalizedNewProjectState(selection);
            QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.errorMessage()));
            const State& finalized_state = *finalized_result.value();
            QCOMPARE(finalized_state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
            QCOMPARE(
                finalized_state.getTileProperties(),
                (State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 }));
            QCOMPARE(finalized_state.maxTiles(), 256);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 0x10);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(1, 0)), 0x45);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(2, 0)), 0xC3);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(3, 0)), 0);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(4, 0)), 0);
            for (const uint16_t cell : finalized_state.map()) {
                QVERIFY(static_cast<int>(cell) < finalized_state.maxTiles());
            }
        }

        // Cropped path.
        {
            config.mapCropRect = QRect(0, 0, 5, 2);
            session.setConfig(config);
            const vchar64::Result<std::unique_ptr<State>> finalized_result
                = session.buildFinalizedNewProjectState(selection);
            QVERIFY2(finalized_result.isOk(), qPrintable(finalized_result.errorMessage()));
            const State& finalized_state = *finalized_result.value();
            QCOMPARE(finalized_state.getMapSize(), QSize(5, 2));
            QCOMPARE(finalized_state.maxTiles(), 256);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(0, 0)), 0x10);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(1, 0)), 0x45);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(2, 0)), 0xC3);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(3, 0)), 0);
            QCOMPARE(finalized_state.getTileIndexFromMap(QPoint(4, 0)), 0);
            for (const uint16_t cell : finalized_state.map()) {
                QVERIFY(static_cast<int>(cell) < finalized_state.maxTiles());
            }
        }
    }

    // 2. ApplyTilesetDiscoveryToConfig copies Formulaic and Tile Table metadata
    //    without altering unrelated map or override buffers.
    {
        ViceRipConfig config;
        config.mapRamAddress = 0x6000;
        config.customMapCellsOverride = { 1U, 2U, 3U };
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        config.tileOrCharColorRamAddress = 0x4400;

        TilesetDiscovery formulaic_discovery;
        formulaic_discovery.sourceKind = TilesetSourceKind::kFormulaicCharset;
        formulaic_discovery.charsetAddress = 0x3000U;
        formulaic_discovery.tileSize = QSize(2, 3);
        formulaic_discovery.tileCount = 40;
        formulaic_discovery.layout = ViceTileLayout::kInterleavedRowMajor;
        formulaic_discovery.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA_SHEET;
        formulaic_discovery.tileInterleaved = 16;

        ApplyTilesetDiscoveryToConfig(formulaic_discovery, config);
        QCOMPARE(config.tilesetMode, ViceTilesetMode::kFormulaic);
        QCOMPARE(config.charsetOrBitmapAddress, uint16_t { 0x3000U });
        QCOMPARE(config.tileSize, QSize(2, 3));
        QCOMPARE(config.tileCount, 40);
        QCOMPARE(config.formulaicLayoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
        QCOMPARE(config.tileInterleaved, 16);
        QCOMPARE(config.mapRamAddress, int32_t { 0x6000 });
        const std::vector<uint16_t> expected_map_override { 1U, 2U, 3U };
        QVERIFY(config.customMapCellsOverride == expected_map_override);
        QCOMPARE(config.foregroundColorMode, static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL));

        TilesetDiscovery seuck_discovery;
        seuck_discovery.sourceKind = TilesetSourceKind::kSeuckBlocks;
        seuck_discovery.address = 0x1A00U;
        seuck_discovery.charsetAddress = 0xF800U;
        seuck_discovery.tileSize = QSize(5, 5);
        seuck_discovery.tileCount = 128;
        seuck_discovery.layout = ViceTileLayout::kInterleavedRowMajor;
        seuck_discovery.tileColorRamAddress = 0xB749;

        ApplyTilesetDiscoveryToConfig(seuck_discovery, config);
        QCOMPARE(config.tilesetMode, ViceTilesetMode::kTileTable);
        QCOMPARE(config.tileTableAddress, uint16_t { 0x1A00U });
        QCOMPARE(config.charsetOrBitmapAddress, uint16_t { 0xF800U });
        QCOMPARE(config.tileSize, QSize(5, 5));
        QCOMPARE(config.tileCount, 128);
        QCOMPARE(config.tileOrCharColorRamAddress, int32_t { 0xB749 });
        QCOMPARE(config.foregroundColorMode, static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE));

        // Tile table discovery without tileColorRamAddress leaves prior color RAM config intact.
        TilesetDiscovery plain_table_discovery;
        plain_table_discovery.sourceKind = TilesetSourceKind::kRamTileTable;
        plain_table_discovery.address = 0xEF00U;
        plain_table_discovery.charsetAddress = 0xD000U;
        plain_table_discovery.tileSize = QSize(8, 8);
        plain_table_discovery.tileCount = 67;
        plain_table_discovery.layout = ViceTileLayout::kInterleavedRowMajorFlipY;
        plain_table_discovery.tileColorRamAddress = -1;

        ApplyTilesetDiscoveryToConfig(plain_table_discovery, config);
        QCOMPARE(config.tilesetMode, ViceTilesetMode::kTileTable);
        QCOMPARE(config.tileTableAddress, uint16_t { 0xEF00U });
        QCOMPARE(config.tileLayout, ViceTileLayout::kInterleavedRowMajorFlipY);
        QCOMPARE(config.tileOrCharColorRamAddress, int32_t { 0xB749 });
        QCOMPARE(config.foregroundColorMode, static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE));
    }
}

void TestViceStudio::testViceMergeTileColorsNoShrinkAndUnbundledExportSafety()
{
    State target;
    target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    // 1. Merge a small 64-tile Arbitrary VICE tileset with explicit tile colors
    //    and verify Text-mode `_tileColors` does not shrink below 1,024 entries.
    vchar64::ViceMergePayload payload;
    payload.isBitmapSource = false;
    payload.tileProperties = State::TileProperties {
        QSize(2, 2),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        64,
    };
    payload.tileTable.resize(64U * 4U, 0U);
    for (size_t i = 0U; i < payload.tileTable.size(); ++i) {
        payload.tileTable[i] = static_cast<uint16_t>(i % 256U);
    }
    payload.tileColors.assign(64U, 3U);
    payload.tileColors[0] = 5U;
    payload.tileColors[63] = 12U;
    payload.hasExplicitTileOrCharColors = true;
    payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;

    vchar64::ViceMergeSelection selection;
    selection.importTileset = true;
    const vchar64::Result<vchar64::ImportReport> merge_result = vchar64::ApplyViceMergeToState(
        target,
        payload,
        selection);
    QVERIFY2(merge_result.isOk(), qPrintable(merge_result.errorMessage()));
    QVERIFY(target.tileColors().size() >= static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(target.tileColors()[0], uint8_t { 5U });
    QCOMPARE(target.tileColors()[63], uint8_t { 12U });

    // 2. Grow Arbitrary tiles beyond 256 via both undoable setTileProperties()
    //    and setTilePropertiesDirect(), then export unbundled RAW colors.
    const State::TileProperties grown_properties {
        QSize(2, 2),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        512,
    };
    target.setTileProperties(grown_properties);
    QVERIFY(target.tileColors().size() >= 512U);
    target.setTileColorDirect(255, 9U);
    target.setTileColorDirect(256, 10U);
    target.setTileColorDirect(511, 14U);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString base_path = temp_dir.filePath(QStringLiteral("cl01_colors.bin"));

    State::ExportProperties export_properties;
    export_properties.format = State::EXPORT_FORMAT_RAW;
    export_properties.features = State::EXPORT_FEATURE_COLORS;
    const vchar64::Result<void> export_result = StateExport::exportProjectAssets(
        target,
        base_path,
        export_properties,
        State::EXPORT_FORMAT_RAW);
    QVERIFY2(export_result.isOk(), qPrintable(export_result.errorMessage()));

    const QString colors_path = State::filenameFixSuffix(base_path, State::EXPORT_FEATURE_COLORS);
    QFile exported_colors(colors_path);
    QVERIFY(exported_colors.open(QIODevice::ReadOnly));
    const QByteArray bytes = exported_colors.readAll();
    QCOMPARE(bytes.size(), static_cast<qsizetype>(512));
    QCOMPARE(static_cast<uint8_t>(bytes[0]), uint8_t { 5U });
    QCOMPARE(static_cast<uint8_t>(bytes[63]), uint8_t { 12U });
    QCOMPARE(static_cast<uint8_t>(bytes[255]), uint8_t { 9U });
    QCOMPARE(static_cast<uint8_t>(bytes[256]), uint8_t { 10U });
    QCOMPARE(static_cast<uint8_t>(bytes[511]), uint8_t { 14U });

    // Also verify setTilePropertiesDirect() enforces the same minimum capacity.
    const State::TileProperties max_text_properties {
        QSize(1, 1),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        State::kMaxArbitraryTiles,
    };
    QVERIFY(target.setTilePropertiesDirect(max_text_properties));
    QVERIFY(target.tileColors().size() >= static_cast<size_t>(State::kMaxArbitraryTiles));
}

void TestViceStudio::testLiveScreenTilesetScannerNearTopOfRamNoClampUb()
{
    // Craft a 64 KiB RAM image with 4 non-formulaic 2x2 blocks tiling the live
    // screen ($0400) and stored at $FFD0..$FFDF so `(65536 - table_start) / 4 == 12 < 16`,
    // exercising the B-20 `std::clamp` boundary without UB under UBSan/ASan.
    std::vector<uint8_t> ram_64k(65536U, 0U);
    std::vector<uint8_t> color_ram(1024U, 1U);
    constexpr uint16_t kScreenAddress = 0x0400U;
    constexpr uint16_t kCharsetAddress = 0x2000U;
    constexpr uint16_t kTopTableAddress = 0xFFD0U;

    const std::array<std::array<uint8_t, 4>, 4> blocks {
        std::array<uint8_t, 4> { 0x11U, 0x37U, 0x73U, 0xB9U },
        std::array<uint8_t, 4> { 0x22U, 0x5DU, 0x91U, 0xE4U },
        std::array<uint8_t, 4> { 0x33U, 0x6AU, 0xA8U, 0xCFU },
        std::array<uint8_t, 4> { 0x44U, 0x8EU, 0xB2U, 0xF1U },
    };

    for (int ty = 0; ty < 12; ++ty) {
        for (int tx = 0; tx < 20; ++tx) {
            const uint32_t hash = (static_cast<uint32_t>(tx + 1) * 2654435761U)
                ^ (static_cast<uint32_t>(ty + 1) * 2246822519U);
            const size_t block_index = static_cast<size_t>((hash >> 24U) & 3U);
            const std::array<uint8_t, 4>& block = blocks[block_index];
            const size_t row0 = static_cast<size_t>(kScreenAddress) + static_cast<size_t>(ty * 2 * 40 + tx * 2);
            const size_t row1 = static_cast<size_t>(kScreenAddress) + static_cast<size_t>((ty * 2 + 1) * 40 + tx * 2);
            ram_64k[row0] = block[0];
            ram_64k[row0 + 1U] = block[1];
            ram_64k[row1] = block[2];
            ram_64k[row1 + 1U] = block[3];
        }
    }

    for (size_t tile_index = 0U; tile_index < blocks.size(); ++tile_index) {
        const size_t dst = static_cast<size_t>(kTopTableAddress) + tile_index * 4U;
        std::copy(blocks[tile_index].begin(), blocks[tile_index].end(), ram_64k.begin() + static_cast<ptrdiff_t>(dst));
    }

    const vchar64::vice::LiveScreenTilesetOutput output = vchar64::vice::DetectLiveScreenTilesets(
        ram_64k.data(),
        color_ram.data(),
        kScreenAddress,
        kCharsetAddress,
        { { static_cast<int>(kCharsetAddress), 2048 } },
        nullptr,
        static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
        vchar64::vice::ReverseMapSearch::kDisabled);

    QVERIFY(!output.canceled);
    QVERIFY(!output.tilesets.empty());
    const vchar64::vice::TilesetDiscovery& discovery = output.tilesets.front();
    QCOMPARE(discovery.sourceKind, vchar64::vice::TilesetSourceKind::kRamTileTable);
    QCOMPARE(discovery.address, kTopTableAddress);
    QCOMPARE(discovery.tileSize, QSize(2, 2));
    QCOMPARE(discovery.tileCount, 12);
    QVERIFY(static_cast<int>(discovery.address) + discovery.tileCount * 4 <= 65536);
}

void TestViceStudio::testViceMergeValidateTilePropertiesAndTableBoundsNoEmptyMacro()
{
    State target;
    target.mapPaint(QPoint(0, 0), 5, false);
    target.mapPaint(QPoint(1, 0), 9, false);
    target.undo(); // Create a redo entry so we verify failed validation preserves Redo history!
    QCOMPARE(target.undoStack()->count(), 2);
    QCOMPARE(target.undoStack()->index(), 1);
    QVERIFY(target.undoStack()->canRedo());

    vchar64::ViceMergeSelection selection;
    selection.importTileset = true;

    // 1. Out-of-bounds tile dimensions (33x32 -> > MAX_TILE_WIDTH & > kMaxTileArea) fail before opening undo macro.
    {
        vchar64::ViceMergePayload bad_area;
        bad_area.tileProperties = State::TileProperties {
            QSize(State::MAX_TILE_WIDTH + 1, State::MAX_TILE_HEIGHT),
            1,
            State::TILE_LAYOUT_FORMULA,
            0,
        };
        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, bad_area, selection);
        QVERIFY(!result.isOk());
        QCOMPARE(target.undoStack()->count(), 2);
        QCOMPARE(target.undoStack()->index(), 1);
        QVERIFY(target.undoStack()->canRedo());
    }

    // 1b. Invalid TileLayoutMode enum value fails cleanly before opening undo macro.
    {
        vchar64::ViceMergePayload bad_layout;
        bad_layout.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            static_cast<State::TileLayoutMode>(99),
            0,
        };
        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, bad_layout, selection);
        QVERIFY(!result.isOk());
        QCOMPARE(target.undoStack()->count(), 2);
        QVERIFY(target.undoStack()->canRedo());
    }

    // 2. Invalid FORMULA_SHEET stride (< tile_width) fails cleanly before opening undo macro.
    {
        vchar64::ViceMergePayload bad_sheet;
        bad_sheet.tileProperties = State::TileProperties {
            QSize(4, 2),
            2, // Invalid: interleaved < tile_width (4)
            State::TILE_LAYOUT_FORMULA_SHEET,
            0,
        };
        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, bad_sheet, selection);
        QVERIFY(!result.isOk());
        QCOMPARE(target.undoStack()->count(), 2);
        QVERIFY(target.undoStack()->canRedo());
    }

    // 3. Invalid Arbitrary interleaved (!= 1) fails cleanly.
    {
        vchar64::ViceMergePayload bad_interleaved;
        bad_interleaved.tileProperties = State::TileProperties {
            QSize(2, 2),
            4, // Invalid for Arbitrary (must be 1)
            State::TILE_LAYOUT_ARBITRARY,
            2,
        };
        bad_interleaved.tileTable.assign(8U, 0U);
        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, bad_interleaved, selection);
        QVERIFY(!result.isOk());
        QCOMPARE(target.undoStack()->count(), 2);
        QVERIFY(target.undoStack()->canRedo());
    }

    // 4. Out-of-range tileTable entry (>= target.activeCharCount()) fails cleanly without mutating target.
    {
        vchar64::ViceMergePayload bad_table;
        bad_table.tileProperties = State::TileProperties {
            QSize(2, 2),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            2,
        };
        bad_table.tileTable = { 0U, 1U, 2U, 3U, 4U, 256U, 6U, 7U };
        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, bad_table, selection);
        QVERIFY(!result.isOk());
        QCOMPARE(target.undoStack()->count(), 2);
        QVERIFY(target.undoStack()->canRedo());
        QCOMPARE(target.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
    }
}

void TestViceStudio::testViceRipMapBuffers40x25GuardAndDormantSceneSizing()
{
    // 1. Live-screen Formulaic 2x2 rip with oversized mapSize (40x25 -> screen_x up to 78, screen_y up to 48)
    //    must clamp out-of-range cells (screen_x >= 40 || screen_y >= 25) to tile 0 & default color,
    //    never reading past the 1,000-byte Screen RAM ($0400..$07E7).
    std::vector<uint8_t> ram_64k(65536U, 0xFFU); // Fill RAM outside Screen RAM with 0xFF sentinel!
    std::vector<uint8_t> color_ram(1024U, 0x05U);
    constexpr uint16_t kScreenRam = 0x0400U;
    std::fill_n(ram_64k.data() + kScreenRam, 1000U, uint8_t { 0U });
    // Put tile 7 (top-left char 28 = 7 * 4) at valid tile cell (19, 12) -> screen (38, 24).
    ram_64k[kScreenRam + 24U * 40U + 38U] = 28U;
    color_ram[24U * 40U + 38U] = 0x0EU;

    vchar64::vice::ViceRipConfig config;
    config.screenRamAddress = kScreenRam;
    config.mapRamAddress = -1; // Live Screen RAM
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
    config.tileSize = QSize(2, 2);
    config.tileInterleaved = 1;
    config.formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
    config.mapSize = QSize(40, 25); // Intentionally oversized for 2x2 live screen (valid bounds: 20x12..13)

    const vchar64::vice::RippedMapData ripped = vchar64::vice::RipMapBuffers(
        ram_64k.data(),
        color_ram.data(),
        config);
    QCOMPARE(ripped.mapSize, QSize(40, 25));
    // Valid cell (19, 12) -> screen (38, 24) resolves tile 7 and color 0x0E.
    QCOMPARE(ripped.mapCells[12U * 40U + 19U], uint16_t { 7U });
    QCOMPARE(ripped.colorCells[12U * 40U + 19U], uint8_t { 0x0EU });
    // Out-of-bounds cell (20, 0) -> screen_x == 40 MUST NOT alias row 1 or read 0xFF!
    QCOMPARE(ripped.mapCells[0U * 40U + 20U], uint16_t { 0U });
    QCOMPARE(ripped.colorCells[0U * 40U + 20U], uint8_t { State::TILE_COLORS_DEFAULT });
    // Out-of-bounds cell (0, 13) -> screen_y == 26 MUST NOT read past Screen RAM!
    QCOMPARE(ripped.mapCells[13U * 40U + 0U], uint16_t { 0U });
    QCOMPARE(ripped.colorCells[13U * 40U + 0U], uint8_t { State::TILE_COLORS_DEFAULT });

    // 2. AnalyzeViceSnapshot dormant multi-char scenes without matched maps must size mapSize == (40/W, 25/H).
    //    Verify both real corpus snapshot and an independent deterministic synthetic dormant 2x2 charset
    //    with no RAM maps so neither assertion can pass vacuously.
    auto verify_dormant_scenes = [](const vchar64::vice::ViceAnalysisResult& analysis, int* out_multichar_count) {
        int multichar_count = 0;
        for (const vchar64::vice::ViceSceneDiscovery& scene : analysis.scenes) {
            if (!scene.isLiveVic && scene.hasTileset && !scene.hasCustomMap && scene.recipe.config.mapRamAddress < 0) {
                const int tile_w = std::max(1, scene.recipe.config.tileSize.width());
                const int tile_h = std::max(1, scene.recipe.config.tileSize.height());
                QCOMPARE(scene.recipe.config.mapSize, QSize(std::max(1, 40 / tile_w), std::max(1, 25 / tile_h)));
                if (tile_w > 1 || tile_h > 1) {
                    ++multichar_count;
                }
            }
        }
        if (out_multichar_count != nullptr) {
            *out_multichar_count = multichar_count;
        }
    };

    const QString boulder_path = SourcePath(QStringLiteral("tests/boulder_dash-cave1.vsf"));
    const auto snapshot_result = vchar64::vice::ViceSnapshot::loadFromFile(boulder_path);
    QVERIFY2(snapshot_result.isOk(), qPrintable(snapshot_result.errorMessage()));
    verify_dormant_scenes(vchar64::vice::AnalyzeViceSnapshot(*snapshot_result.value()), nullptr);

    {
        // Active VIC points at $1000 (d018 = 0x14) with empty Screen RAM ($0400) and zero map candidates;
        // dormant Linear 2x2 Formulaic charset resides at $2000 with >= 24 distinct byte values.
        std::array<uint8_t, 65536> synth_ram { };
        std::array<uint8_t, 1024> synth_color_ram { };
        synth_color_ram.fill(0x0FU);
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x14U);
        constexpr std::array<uint8_t, 16> kLeftMasks {
            0x01U, 0x03U, 0x05U, 0x07U, 0x09U, 0x0BU, 0x0DU, 0x0FU,
            0x13U, 0x17U, 0x1BU, 0x1FU, 0x25U, 0x2BU, 0x3DU, 0x71U
        };
        constexpr std::array<uint8_t, 16> kRightMasks {
            0x80U, 0xC0U, 0xA0U, 0xE0U, 0x90U, 0xD0U, 0xB0U, 0xF0U,
            0xC8U, 0xE8U, 0xD8U, 0xF8U, 0xA4U, 0xD4U, 0xBCU, 0x8EU
        };
        for (int tile_index = 0; tile_index < 48; ++tile_index) {
            const uint8_t left_fill = kLeftMasks[static_cast<size_t>(tile_index % 16)];
            const uint8_t right_fill = kRightMasks[static_cast<size_t>(tile_index % 16)];
            const int top_start = 1 + (tile_index % 4);
            const int bottom_end = 6 - (tile_index % 4);
            const uint8_t char_tl = static_cast<uint8_t>(tile_index * 4 + 0);
            const uint8_t char_tr = static_cast<uint8_t>(tile_index * 4 + 1);
            const uint8_t char_bl = static_cast<uint8_t>(tile_index * 4 + 2);
            const uint8_t char_br = static_cast<uint8_t>(tile_index * 4 + 3);
            for (int row = 0; row < 8; ++row) {
                synth_ram[static_cast<size_t>(0x2000 + char_tl * 8 + row)] = (row >= top_start) ? left_fill : uint8_t { 0x00U };
                synth_ram[static_cast<size_t>(0x2000 + char_tr * 8 + row)] = (row >= top_start) ? right_fill : uint8_t { 0x00U };
                synth_ram[static_cast<size_t>(0x2000 + char_bl * 8 + row)] = (row <= bottom_end) ? left_fill : uint8_t { 0x00U };
                synth_ram[static_cast<size_t>(0x2000 + char_br * 8 + row)] = (row <= bottom_end) ? right_fill : uint8_t { 0x00U };
            }
        }
        const auto synth_snapshot = vchar64::vice::ViceSnapshot::fromRawMemory(
            { synth_ram },
            synth_color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("SynthDormantUnmatched2x2"));
        QVERIFY2(synth_snapshot.isOk(), qPrintable(synth_snapshot.errorMessage()));
        const vchar64::vice::ViceAnalysisResult synth_analysis = vchar64::vice::AnalyzeViceSnapshot(*synth_snapshot.value());
        int synth_dormant_multichar = 0;
        for (const vchar64::vice::ViceSceneDiscovery& scene : synth_analysis.scenes) {
            if (!scene.isLiveVic && scene.hasTileset && !scene.hasCustomMap && scene.recipe.config.mapRamAddress < 0) {
                if (scene.recipe.config.tileSize == QSize(2, 2)) {
                    QCOMPARE(scene.recipe.config.mapSize, QSize(20, 12));
                    ++synth_dormant_multichar;
                }
            }
        }
        QVERIFY2(synth_dormant_multichar > 0, "Expected synthetic unmatched dormant 2x2 scene with mapSize 20x12");
        int verified_synth_multichar = 0;
        verify_dormant_scenes(synth_analysis, &verified_synth_multichar);
        QVERIFY(verified_synth_multichar >= synth_dormant_multichar);
    }
}

void TestViceStudio::testViceMergeEcmModeBlockingAndHardwarePlatformWarning()
{
    // 1. Standard 256-char payload -> ECM target: blocks charset/tileset/materials/map, allows VIC colors only.
    {
        State ecm_target;
        ecm_target.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        vchar64::ViceMergePayload hires_payload;
        hires_payload.characterMode = State::CHARACTER_MODE_HIRES;
        hires_payload.charset = State::makeDefaultCharsetBuffer();
        hires_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        hires_payload.mapSize = QSize(40, 25);
        hires_payload.mapCells.assign(1000U, 0U);
        hires_payload.vicBgColors = { 0U, 2U, 5U, 6U };

        const vchar64::ViceMergeCompatibility compat = vchar64::CheckViceMergeCompatibility(ecm_target, hires_payload);
        QVERIFY(!compat.canMergeCharset);
        QVERIFY(!compat.canMergeTileset);
        QVERIFY(!compat.canMergeMaterials);
        QVERIFY(!compat.canMergeMap);
        QVERIFY(!compat.canMergeMapIfTilesetImported);
        QVERIFY(compat.canMergeVicColors);
        QVERIFY(!compat.incompatibilityReason.isEmpty());
        QVERIFY(compat.compatibilityWarning.isEmpty());

        vchar64::ViceMergeSelection merge_tileset;
        merge_tileset.importTileset = true;
        QVERIFY(!vchar64::ApplyViceMergeToState(ecm_target, hires_payload, merge_tileset).isOk());

        // VIC-II colors-only merge still succeeds cleanly.
        vchar64::ViceMergeSelection merge_colors;
        merge_colors.importVicColors = true;
        QVERIFY(vchar64::ApplyViceMergeToState(ecm_target, hires_payload, merge_colors).isOk());
    }

    // 2. ECM payload -> Standard Hi-Res target: also blocked; ECM -> ECM allowed!
    {
        State hires_target;
        State ecm_target;
        ecm_target.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);

        vchar64::ViceMergePayload ecm_payload;
        ecm_payload.characterMode = State::CHARACTER_MODE_EXTENDED_COLOR;
        ecm_payload.charset = State::makeDefaultCharsetBuffer();
        ecm_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        ecm_payload.mapSize = QSize(40, 25);
        ecm_payload.mapCells.assign(1000U, 0U);

        const vchar64::ViceMergeCompatibility mismatch = vchar64::CheckViceMergeCompatibility(hires_target, ecm_payload);
        QVERIFY(!mismatch.canMergeCharset);
        QVERIFY(!mismatch.canMergeTileset);
        QVERIFY(!mismatch.canMergeMap);
        QVERIFY(!mismatch.incompatibilityReason.isEmpty());

        const vchar64::ViceMergeCompatibility matched = vchar64::CheckViceMergeCompatibility(ecm_target, ecm_payload);
        QVERIFY(matched.canMergeCharset);
        QVERIFY(matched.canMergeTileset);
        QVERIFY(matched.canMergeMap);
        QVERIFY(matched.incompatibilityReason.isEmpty());
    }

    // 3. ViceRipSession::buildFinalizedMergePayload() populates payload.characterMode accurately.
    {
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        banks[0].fill(0U);
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(1U);
        std::array<uint8_t, 64> vic_regs { };
        vic_regs[0x11] = 0x5BU; // ECM bit 6 set
        vic_regs[0x16] = 0x08U;
        vic_regs[0x18] = 0x18U;
        const auto snap_res = vchar64::vice::ViceSnapshot::fromRawMemory(
            std::move(banks), color_ram, vic_regs, 0x03U, false, QStringLiteral("EcmModeCheck"));
        QVERIFY(snap_res.isOk());

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snap_res.value());
        vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap_res.value());
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        const vchar64::ViceMergePayload built = session.buildFinalizedMergePayload(sel);
        QCOMPARE(built.characterMode, State::CHARACTER_MODE_EXTENDED_COLOR);
    }

    // 4. Non-VIC-II target HardwarePlatform (Atari 8-bit) produces a clear compatibilityWarning and report warning.
    {
        State atari_target;
        atari_target.setHardwarePlatformDirect(vchar64::HardwarePlatform::kAtari8BitAntic);

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_HIRES;
        payload.charset = State::makeDefaultCharsetBuffer();
        payload.charset[0] = 0xAAU;
        payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };

        const vchar64::ViceMergeCompatibility compat = vchar64::CheckViceMergeCompatibility(atari_target, payload);
        QVERIFY(compat.canMergeCharset);
        QVERIFY(compat.incompatibilityReason.isEmpty());
        QVERIFY(!compat.compatibilityWarning.isEmpty());
        QVERIFY(compat.compatibilityWarning.contains(QStringLiteral("Atari")));

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(atari_target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.errorMessage()));
        QVERIFY(!merged.value().warnings.isEmpty());
    }
}

void TestViceStudio::testRenderViceMapCandidateThumbnailSmallMaxDimensionsAndExtremeAspects()
{
    State state;
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    state.setColorForPen(State::PEN_BACKGROUND, 0);
    state.setColorForPen(State::PEN_FOREGROUND, 1);
    // Paint tile 1 solid foreground so rendered thumbnail has non-background pixels.
    QList<QPoint> full_glyph_pixels;
    full_glyph_pixels.reserve(64);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            full_glyph_pixels.append(QPoint(x, y));
        }
    }
    state.tilePaintPixels(1, full_glyph_pixels, State::PEN_FOREGROUND, false);

    const vchar64::ViceTileMicroAtlas atlas = vchar64::BuildViceTileMicroAtlas(state);
    QVERIFY(!atlas.tiles.empty());

    std::array<uint8_t, 65536> ram { };
    ram.fill(1U);

    // Every maxThumbWidth/maxThumbHeight < 24 used to trigger std::clamp(hi < lo) UB!
    const std::array<QSize, 5> small_bounds = {
        QSize(1, 1),
        QSize(16, 16),
        QSize(20, 20),
        QSize(23, 12),
        QSize(12, 23),
    };
    const std::array<QSize, 3> map_shapes = {
        QSize(40, 25),
        QSize(256, 2), // Extreme wide aspect ratio
        QSize(2, 256), // Extreme tall aspect ratio
    };

    for (const QSize& bounds : small_bounds) {
        for (const QSize& map_shape : map_shapes) {
            const QImage thumb = vchar64::RenderViceMapCandidateThumbnail(
                atlas,
                ram.data(),
                0x2000U,
                map_shape.width(),
                map_shape.height(),
                vchar64::vice::ViceMapLayout::kRowMajor,
                false,
                bounds.width(),
                bounds.height());
            QVERIFY(!thumb.isNull());
            QVERIFY(thumb.width() >= 1);
            QVERIFY(thumb.height() >= 1);
            QVERIFY(thumb.width() <= std::max(16, bounds.width()));
            QVERIFY(thumb.height() <= std::max(16, bounds.height()));
            // Verify non-background pixels actually rendered.
            QVERIFY(thumb.pixel(0, 0) != atlas.backgroundRgb);
        }
    }
}

void TestViceStudio::testPonytailAuditRecipeAndRipperMapCellCap()
{
    // 1. Crafted 4096x4096 JSON recipe is capped to 65,536 8-bit RAM cells,
    //    32,768 16-bit LE RAM cells, and 40x25 Live Screen RAM cells.
    {
        const QByteArray crafted_8bit = QByteArrayLiteral(
            "{\"schemaVersion\":2,\"mapSourceCustom\":true,\"mapWidth\":4096,\"mapHeight\":4096}");
        const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed_8bit
            = vchar64::vice::DeserializeViceRipRecipeJson(crafted_8bit);
        QVERIFY(parsed_8bit.isOk());
        const QSize size_8bit = parsed_8bit.value().config.mapSize;
        QVERIFY(static_cast<int64_t>(size_8bit.width()) * size_8bit.height() <= 65536LL);

        const QByteArray crafted_16bit = QByteArrayLiteral(
            "{\"schemaVersion\":2,\"mapSourceCustom\":true,\"map16BitLE\":true,\"mapWidth\":4096,\"mapHeight\":4096}");
        const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed_16bit
            = vchar64::vice::DeserializeViceRipRecipeJson(crafted_16bit);
        QVERIFY(parsed_16bit.isOk());
        const QSize size_16bit = parsed_16bit.value().config.mapSize;
        QVERIFY(static_cast<int64_t>(size_16bit.width()) * size_16bit.height() <= 32768LL);

        const QByteArray crafted_live = QByteArrayLiteral(
            "{\"schemaVersion\":2,\"mapSourceCustom\":false,\"mapWidth\":4096,\"mapHeight\":4096}");
        const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed_live
            = vchar64::vice::DeserializeViceRipRecipeJson(crafted_live);
        QVERIFY(parsed_live.isOk());
        QCOMPARE(parsed_live.value().config.mapSize, QSize(40, 25));
    }

    // 2. RipMapBuffers enforces the same cell ceiling directly.
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        vchar64::vice::ViceRipConfig config;
        config.mapRamAddress = 0x2000;
        config.mapSize = QSize(4096, 4096);
        const vchar64::vice::RippedMapData ripped = vchar64::vice::RipMapBuffers(
            ram.data(),
            color_ram.data(),
            config);
        QVERIFY(ripped.mapCells.size() <= 65536U);
    }

    // 3. Finding 19 drift fix: ClassifyMemoryPages uses CollectBaselineCodeRanges()
    //    so a page filled with PETSCII spaces (0x20) is never misclassified as kCode6502.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        std::fill_n(ram->data() + 0x5000, 256, uint8_t { 0x20U });
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(1U);
        std::array<uint8_t, 64> vic_regs { };
        vic_regs[0x11] = 0x1BU;
        vic_regs[0x18] = 0x14U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                { *ram },
                color_ram,
                vic_regs,
                0x03U,
                false,
                QStringLiteral("PetsciiSpaces"));
        QVERIFY(snap.isOk());
        const vchar64::vice::ViceAnalysisResult analysis
            = vchar64::vice::AnalyzeViceSnapshot(*snap.value(), 0);
        QVERIFY(analysis.pageMap[0x50] != vchar64::vice::MemoryRegionKind::kCode6502);
    }
}

void TestViceStudio::testViceRipSessionMultiCharsetNewProjectAndMergePayload()
{
    std::array<uint8_t, 65536> ram_bank0 { };
    ram_bank0.fill(0U);
    std::fill_n(ram_bank0.data() + 0x2000, State::CHAR_BUFFER_SIZE, uint8_t { 0x11U });
    std::fill_n(ram_bank0.data() + 0x2800, State::CHAR_BUFFER_SIZE, uint8_t { 0x22U });
    std::fill_n(ram_bank0.data() + 0x3800, State::CHAR_BUFFER_SIZE, uint8_t { 0x33U });
    // Simple 2x2 tile table at $4000 (16 tiles = 64 bytes).
    for (int i = 0; i < 64; ++i) {
        ram_bank0[0x4000U + static_cast<size_t>(i)] = static_cast<uint8_t>((i + 1) & 0xFF);
    }
    // Simple materials table at $4200 (256 bytes).
    for (int i = 0; i < 256; ++i) {
        ram_bank0[0x4200U + static_cast<size_t>(i)] = static_cast<uint8_t>((i % 5) + 1);
    }

    std::array<uint8_t, 65536> ram_bank1 { };
    ram_bank1.fill(0xAAU);

    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(1U);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11] = 0x1BU;
    vic_regs[0x16] = 0x18U;
    vic_regs[0x18] = 0x1AU; // Screen $0400, Charset $2800 in VIC bank 0.
    vic_regs[0x21] = 0x00U;
    vic_regs[0x22] = 0x0BU;
    vic_regs[0x23] = 0x0CU;

    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap_res
        = vchar64::vice::ViceSnapshot::fromRawMemory(
            { ram_bank0, ram_bank1 },
            color_ram,
            vic_regs,
            /*cia2Ora=*/0x03U,
            /*isC128=*/true,
            QStringLiteral("MultiBankC128"));
    QVERIFY(snap_res.isOk());

    vchar64::vice::ViceRipSession session;
    session.setSnapshot(snap_res.value());

    vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap_res.value());
    cfg.charsetOrBitmapAddress = 0x2800U;
    cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
    cfg.tileTableAddress = 0x4000U;
    cfg.tileSize = QSize(2, 2);
    cfg.tileCount = 16;
    cfg.charMaterialsRamAddress = 0x4200;
    session.setConfig(cfg);
    QVERIFY(session.syncDirtyStages() != 0U);

    vchar64::ViceMergeSelection full_sel;
    full_sel.importCharset = true;
    full_sel.importTileset = true;
    full_sel.importMaterials = true;
    full_sel.importMap = true;
    full_sel.importVicColors = true;

    // 1. Single-charset New Project keeps Bank 0 unnamed ("Bank 0" default).
    {
        const vchar64::Result<std::unique_ptr<State>> single = session.buildFinalizedNewProjectState(full_sel);
        QVERIFY(single.isOk());
        const State& st = *single.value();
        QCOMPARE(st.bankCount(), 1);
        QVERIFY(st.rawBankName(0).isEmpty());
        QVERIFY(!st.hasCustomBankNames());
        QCOMPARE(st.bankName(0), QStringLiteral("Bank 0"));
        QCOMPARE(st.charset()[0], uint8_t { 0x22U });
    }

    // 2. Multi-charset New Project deduplicates primary, sorts extras ascending,
    //    names Bank 0..N "$XXXX", and initializes extra banks as charset-only.
    session.setExtraCharsetAddresses({ 0x3800U, 0x2000U, 0x2800U, 0x2000U });
    const std::vector<uint16_t> effective = session.effectiveExtraCharsetAddresses();
    QCOMPARE(effective.size(), size_t { 2U });
    QCOMPARE(effective[0], uint16_t { 0x2000U });
    QCOMPARE(effective[1], uint16_t { 0x3800U });

    {
        const vchar64::Result<std::unique_ptr<State>> multi = session.buildFinalizedNewProjectState(full_sel);
        QVERIFY(multi.isOk());
        State& st = *multi.value();
        QCOMPARE(st.bankCount(), 3);
        QCOMPARE(st.activeBankIndex(), 0);
        QCOMPARE(st.rawBankName(0), QStringLiteral("$2800"));
        QCOMPARE(st.rawBankName(1), QStringLiteral("$2000"));
        QCOMPARE(st.rawBankName(2), QStringLiteral("$3800"));

        // Bank 0 retains primary charset, arbitrary tileset, and materials.
        QCOMPARE(st.charset()[0], uint8_t { 0x22U });
        QCOMPARE(st.getTileProperties().size, QSize(2, 2));
        QCOMPARE(st.tileTable()[0], uint16_t { 1U });
        QCOMPARE(st.getCharMaterial(0), uint8_t { 1U });

        // Bank 1 ($2000) and Bank 2 ($3800) have ripped charset bytes only.
        st.setActiveBankIndex(1);
        QCOMPARE(st.charset()[0], uint8_t { 0x11U });
        QCOMPARE(st.tileTable().size(), size_t { 16U * 4U });
        QCOMPARE(st.tileTable()[0], uint16_t { 0U });
        QCOMPARE(st.getCharMaterial(0), uint8_t { 0U });

        st.setActiveBankIndex(2);
        QCOMPARE(st.charset()[0], uint8_t { 0x33U });
        QCOMPARE(st.tileTable().size(), size_t { 16U * 4U });
        QCOMPARE(st.tileTable()[0], uint16_t { 0U });
        QCOMPARE(st.getCharMaterial(0), uint8_t { 0U });
    }

    // 3. Merge payload carries formatted bank names and respects importCharset.
    {
        const vchar64::ViceMergePayload payload = session.buildFinalizedMergePayload(
            full_sel,
            QStringLiteral("level2"));
        QCOMPARE(payload.primaryCharsetBankName, QStringLiteral("level2 $2800"));
        QCOMPARE(payload.extraCharsetBanks.size(), size_t { 2U });
        QCOMPARE(payload.extraCharsetBanks[0].name, QStringLiteral("level2 $2000"));
        QCOMPARE(payload.extraCharsetBanks[0].charset[0], uint8_t { 0x11U });
        QCOMPARE(payload.extraCharsetBanks[1].name, QStringLiteral("level2 $3800"));
        QCOMPARE(payload.extraCharsetBanks[1].charset[0], uint8_t { 0x33U });

        vchar64::ViceMergeSelection no_charset_sel = full_sel;
        no_charset_sel.importCharset = false;
        const vchar64::ViceMergePayload no_charset_payload = session.buildFinalizedMergePayload(
            no_charset_sel,
            QStringLiteral("level2"));
        QVERIFY(no_charset_payload.extraCharsetBanks.empty());
    }

    // 4. Bitmap mode suppresses effective extra charsets; RAM bank change clears them.
    {
        vchar64::vice::ViceRipConfig bmp_cfg = cfg;
        bmp_cfg.pictureRipMode = true;
        bmp_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        session.setConfig(bmp_cfg);
        QVERIFY(session.syncDirtyStages() != 0U);
        QVERIFY(session.effectiveExtraCharsetAddresses().empty());

        const vchar64::Result<std::unique_ptr<State>> bmp_state = session.buildFinalizedNewProjectState(full_sel);
        QVERIFY(bmp_state.isOk());
        QVERIFY(bmp_state.value()->isBitmapMode());
        QCOMPARE(bmp_state.value()->bankCount(), 1);

        // Switching back to Text restores stored extras on the same RAM bank.
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.effectiveExtraCharsetAddresses().size(), size_t { 2U });

        // Switching C128 RAM bank clears extra charset addresses.
        vchar64::vice::ViceRipConfig bank1_cfg = cfg;
        bank1_cfg.ramBank = 1;
        session.setConfig(bank1_cfg);
        QVERIFY(session.extraCharsetAddresses().empty());
        QVERIFY(session.effectiveExtraCharsetAddresses().empty());
    }
}

void TestViceStudio::testApplyViceMergeToStateMultiCharsetBanksAndUndoRedo()
{
    auto make_filled_charset = [](uint8_t byte_value) {
        State::CharsetBuffer buf(static_cast<size_t>(State::CHAR_BUFFER_SIZE), byte_value);
        return buf;
    };

    // Case A: Add as New Bank + Arbitrary Tileset (different tileCount) + Materials +
    // New Map Tab + 2 Extra Banks -> Bank 0 & Map 0 stay completely untouched; 1 Undo reverts all.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        const State::CharsetBuffer bank0_charset = make_filled_charset(0xAAU);
        target.setCharsetBytes(bank0_charset.data(), bank0_charset.size());
        std::vector<uint16_t> bank0_table(40U * 4U, uint16_t { 3U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 40 },
            bank0_table));
        std::vector<uint8_t> bank0_materials(256U, uint8_t { 7U });
        target.setCharMaterialsDirect(bank0_materials.data(), bank0_materials.size());
        State::MapBuffer map0(20U * 12U, uint16_t { 35U });
        QVERIFY(target.replaceActiveMapDirect(QSize(20, 12), map0, State::ColorMapBuffer(20U * 12U, uint8_t { 1U })));
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        payload.charset = make_filled_charset(0xBBU);
        payload.primaryCharsetBankName = QStringLiteral("lvl2 $2800");
        payload.extraCharsetBanks.push_back({ QStringLiteral("lvl2 $2000"), make_filled_charset(0xCCU) });
        payload.extraCharsetBanks.push_back({ QStringLiteral("lvl2 $3800"), make_filled_charset(0xDDU) });
        payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 };
        payload.tileTable.assign(16U * 4U, uint16_t { 9U });
        payload.charMaterials.assign(256U, uint8_t { 4U });
        payload.mapSize = QSize(10, 8);
        payload.mapCells.assign(80U, uint16_t { 12U });
        payload.colorCells.assign(80U, uint8_t { 5U });
        payload.vicBgColors = { 0U, 2U, 3U, 0U };

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        sel.importTileset = true;
        sel.importMaterials = true;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        sel.newMapName = QStringLiteral("Level 2");
        sel.importVicColors = true;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.bankCount(), 4);
        QCOMPARE(target.activeBankIndex(), 1);
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.mapBankIndex(0), 0);
        QCOMPARE(target.mapBankIndex(1), 1);

        // Bank 1 (new primary bank) got primary charset, 16-tile table, and materials.
        QCOMPARE(target.rawBankName(1), QStringLiteral("lvl2 $2800"));
        QCOMPARE(target.charset()[0], uint8_t { 0xBBU });
        QCOMPARE(target.getTileProperties().tileCount, 16);
        QCOMPARE(target.tileTable()[0], uint16_t { 9U });
        QCOMPARE(target.getCharMaterial(0), uint8_t { 4U });

        // Extra banks 2 and 3 got their charsets and names.
        QCOMPARE(target.rawBankName(2), QStringLiteral("lvl2 $2000"));
        QCOMPARE(target.rawBankName(3), QStringLiteral("lvl2 $3800"));
        target.setActiveBankIndex(2);
        QCOMPARE(target.charset()[0], uint8_t { 0xCCU });
        QCOMPARE(target.getCharMaterial(0), uint8_t { 0U });
        target.setActiveBankIndex(3);
        QCOMPARE(target.charset()[0], uint8_t { 0xDDU });

        // Bank 0 and Map 0 were NOT corrupted or clamped by Bank 1's smaller tileCount.
        target.setActiveBankIndex(0);
        QCOMPARE(target.charset()[0], uint8_t { 0xAAU });
        QCOMPARE(target.getTileProperties().tileCount, 40);
        QCOMPARE(target.tileTable()[0], uint16_t { 3U });
        QCOMPARE(target.getCharMaterial(0), uint8_t { 7U });
        QCOMPARE(target.mapAt(0)[0], uint16_t { 35U });

        // Single Undo reverts all banks, maps, and bindings atomically.
        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.activeBankIndex(), 0);
        QCOMPARE(target.getMapCount(), 1);
        QCOMPARE(target.mapBankIndex(0), 0);
        QCOMPARE(target.charset()[0], uint8_t { 0xAAU });
        QCOMPARE(target.getTileProperties().tileCount, 40);
        QCOMPARE(target.mapAt(0)[0], uint16_t { 35U });

        // Redo replays cleanly.
        target.redo();
        QCOMPARE(target.bankCount(), 4);
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.mapBankIndex(1), 1);
        QCOMPARE(target.mapAt(0)[0], uint16_t { 35U });
    }

    // Case B: Add as New Bank + Replace Active Map binds the active map to the new bank.
    {
        State target;
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.charset = make_filled_charset(0x55U);
        payload.primaryCharsetBankName = QStringLiteral("snap $2000");
        payload.tileProperties = target.getTileProperties();
        payload.mapSize = QSize(40, 25);
        payload.mapCells.assign(1000U, uint16_t { 42U });
        payload.colorCells.assign(1000U, uint8_t { 3U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY(merged.isOk());
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 1);
        QCOMPARE(target.mapBankIndex(0), 1);
        QCOMPARE(target.map()[0], uint16_t { 42U });

        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.activeBankIndex(), 0);
        QCOMPARE(target.mapBankIndex(0), 0);
    }

    // Case C: Replace Active Bank + Extra Banks overwrites Bank 0, appends extras, keeps active Bank 0.
    {
        State target;
        const uint8_t orig_byte = target.charset()[0];
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.charset = make_filled_charset(0x66U);
        payload.extraCharsetBanks.push_back({ QStringLiteral("snap $3000"), make_filled_charset(0x77U) });
        payload.tileProperties = target.getTileProperties();

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kReplaceActiveBank;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY(merged.isOk());
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 0);
        QCOMPARE(target.charset()[0], uint8_t { 0x66U });
        QCOMPARE(target.rawBankName(1), QStringLiteral("snap $3000"));
        target.setActiveBankIndex(1);
        QCOMPARE(target.charset()[0], uint8_t { 0x77U });

        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.activeBankIndex(), 0);
        QCOMPARE(target.charset()[0], orig_byte);
    }

    // Case D: Add as New Bank + global layout transition (1x1 Formulaic -> 2x2 Arbitrary)
    // keeps Bank 0's inactive tileTable materialized and undoable.
    {
        State target;
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.charset = make_filled_charset(0x44U);
        payload.primaryCharsetBankName = QStringLiteral("arb $2000");
        payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 12 };
        payload.tileTable.assign(12U * 4U, uint16_t { 2U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        sel.importTileset = true;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY(merged.isOk());
        QCOMPARE(target.bankCount(), 2);
        QVERIFY(target.isArbitraryTileLayout());
        QCOMPARE(target.getTileProperties().size, QSize(2, 2));

        // Bank 0 must also have a valid materialized 2x2 Arbitrary tile table.
        target.setActiveBankIndex(0);
        QCOMPARE(target.tileTable().size(), static_cast<size_t>(target.getTileProperties().tileCount) * 4U);

        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QVERIFY(!target.isArbitraryTileLayout());
        QCOMPARE(target.getTileProperties().size, QSize(1, 1));
    }

    // Case E: Capacity limit and invalid extra charset buffer size fail atomically.
    {
        State full_target;
        std::vector<State::CharsetBank> max_banks(static_cast<size_t>(State::kMaxCharsetBanks));
        for (size_t i = 1U; i < max_banks.size(); ++i) {
            max_banks[i].charset = make_filled_charset(static_cast<uint8_t>(i));
        }
        full_target.setCharsetBanksDirect(
            std::move(max_banks),
            full_target.mapBankIndices(),
            std::vector<State::RoomBankMap>(full_target.mapBankIndices().size()));
        full_target.clearUndoStack();
        QCOMPARE(full_target.bankCount(), State::kMaxCharsetBanks);

        vchar64::ViceMergePayload payload;
        payload.charset = make_filled_charset(0x99U);
        payload.tileProperties = full_target.getTileProperties();

        vchar64::ViceMergeSelection add_sel;
        add_sel.importCharset = true;
        add_sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;

        QVERIFY(!vchar64::CheckViceMergeBankCapacity(full_target, payload, add_sel).isOk());
        QVERIFY(!vchar64::ApplyViceMergeToState(full_target, payload, add_sel).isOk());
        QCOMPARE(full_target.undoStack()->count(), 0);
        QCOMPARE(full_target.bankCount(), State::kMaxCharsetBanks);

        // Bad extra charset buffer size is rejected before opening undo macro.
        State small_target;
        small_target.clearUndoStack();
        vchar64::ViceMergePayload bad_extra = payload;
        bad_extra.extraCharsetBanks.push_back({ QStringLiteral("bad"), State::CharsetBuffer(128U, uint8_t { 1U }) });
        vchar64::ViceMergeSelection replace_sel;
        replace_sel.importCharset = true;
        replace_sel.charsetMode = vchar64::ViceCharsetMergeMode::kReplaceActiveBank;
        QVERIFY(!vchar64::ApplyViceMergeToState(small_target, bad_extra, replace_sel).isOk());
        QCOMPARE(small_target.undoStack()->count(), 0);
        QCOMPARE(small_target.bankCount(), 1);
    }
}

void TestViceStudio::testWave2ViceMergeBankBindingBeforeMapReplaceAndNewTab()
{
    auto make_filled_charset = [](uint8_t byte_value) {
        return State::CharsetBuffer(static_cast<size_t>(State::CHAR_BUFFER_SIZE), byte_value);
    };

    // Case 1: kReplaceActiveMap + kAddNewBank into a larger tileset (16 -> 80 tiles)
    // must bind Map 0 to the new bank (and clear stale room bank overrides pointing
    // at a smaller bank) BEFORE painting cells so tiles >= 16 are NOT clamped to 15.
    // Undo/Redo must revert cleanly.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        std::vector<uint16_t> bank0_table(16U * 4U, uint16_t { 2U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_table));
        const int existing_bank1 = target.addCharsetBank(QStringLiteral("SmallBank1"), -1, nullptr, -1, -1);
        QCOMPARE(existing_bank1, 1);
        target.setTileProperties(State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 });
        target.setMapBankIndex(0, 1);
        State::MapBuffer map0(4U * 4U, uint16_t { 5U });
        QVERIFY(target.replaceActiveMapDirect(QSize(4, 4), map0, State::ColorMapBuffer(16U, uint8_t { 1U })));
        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2);
        target.setRoomGridDirect(grid);
        target.setRoomBankOverride(0, 0, 0);
        QCOMPARE(target.roomBankOverride(0, 0), 0);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        payload.charset = make_filled_charset(0xABU);
        payload.primaryCharsetBankName = QStringLiteral("LargeBank");
        payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 80 };
        payload.tileTable.assign(80U * 4U, uint16_t { 4U });
        payload.mapSize = QSize(4, 4);
        payload.mapCells.assign(16U, uint16_t { 65U });
        payload.colorCells.assign(16U, uint8_t { 3U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        sel.importTileset = true;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.bankCount(), 3);
        QCOMPARE(target.activeBankIndex(), 2);
        QCOMPARE(target.mapBankIndex(0), 2);
        QVERIFY(!target.hasRoomBankOverrides(0));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 65);
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(3, 3)), 65);

        target.undo();
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 1);
        QCOMPARE(target.mapBankIndex(0), 1);
        QCOMPARE(target.roomBankOverride(0, 0), 0);
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 5);

        target.redo();
        QCOMPARE(target.bankCount(), 3);
        QCOMPARE(target.mapBankIndex(0), 2);
        QVERIFY(!target.hasRoomBankOverrides(0));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 65);
    }

    // Case 2: kAddNewMapTab when adds_primary_bank is false and Bank 1 (80 tiles)
    // is active must bind the new map tab to Bank 1 (not Bank 0).
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        std::vector<uint16_t> bank0_table(16U, uint16_t { 1U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_table));
        const int bank1 = target.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        target.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 80 });
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_HIRES;
        payload.tileProperties = target.getTileProperties();
        payload.mapSize = QSize(4, 2);
        payload.mapCells.assign(8U, uint16_t { 65U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = false;
        sel.importTileset = false;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        sel.newMapName = QStringLiteral("Bank1Map");

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.mapBankIndex(1), 1);
        QCOMPARE(target.getTileIndexFromMap(1, QPoint(0, 0)), 65);

        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.mapBankIndex(1), 1);
        QCOMPARE(target.getTileIndexFromMap(1, QPoint(0, 0)), 65);
    }

    // Case 3: kReplaceActiveMap + kReplaceActiveBank while Bank 1 (80 tiles) is active
    // and Map 0 was bound to Bank 0 (16 tiles) rebinds Map 0 to Bank 1 before painting.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        std::vector<uint16_t> bank0_table(16U, uint16_t { 1U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_table));
        const int bank1 = target.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        target.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 80 });
        QCOMPARE(target.mapBankIndex(0), 0);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_HIRES;
        payload.charset = make_filled_charset(0x7EU);
        payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 80 };
        payload.tileTable.assign(80U, uint16_t { 3U });
        payload.mapSize = QSize(4, 2);
        payload.mapCells.assign(8U, uint16_t { 72U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kReplaceActiveBank;
        sel.importTileset = true;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.mapBankIndex(0), 1);
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 72);
    }
}

void TestViceStudio::testWave3VicClusterPassBScanSessionClearAndCapacity()
{
    // 1. #34: VicRegisterCluster::registerCount() includes d011 and d016.
    {
        vchar64::vice::VicRegisterCluster cluster;
        QCOMPARE(cluster.registerCount(), 0);
        cluster.d011 = 0x1BU;
        QCOMPARE(cluster.registerCount(), 1);
        cluster.d016 = 0x18U;
        QCOMPARE(cluster.registerCount(), 2);
        cluster.d018 = 0x14U;
        cluster.d021 = 0x00U;
        QCOMPARE(cluster.registerCount(), 4);
    }

    // 2. #35: ScanViceTilesetDiscoveries accepts unaligned charset (including $FC00 wrap),
    //    supports isEcm = true, and deduplicates kRamTileTable hits.
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        std::array<uint8_t, 64> vic { };
        vic[0x11U] = 0x5BU; // ECM enabled
        vic[0x18U] = 0x14U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory({ ram }, color_ram, vic, 0x03U, false, QStringLiteral("Wave3PassB"));
        QVERIFY(snap.isOk());

        // Unaligned wraparound address $FC00 (straddles $FFFF) + ECM mode must not crash or fail.
        const vchar64::vice::ViceTilesetScanResult res = vchar64::vice::ScanViceTilesetDiscoveries(
            *snap.value(),
            0,
            0xFC00U,
            0x0400U,
            false,
            { },
            { },
            nullptr,
            8,
            /*isEcm=*/true);
        QVERIFY(!res.wasCanceled);
        QCOMPARE(res.charsetAddress, uint16_t { 0xFC00U });
    }

    // 3. #37: ViceRipSession::buildFinalizedNewProjectState() clears charColors & tileColors
    //    and resets foregroundColorMode when importTileset == false even on 1x1 rips.
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        // Put distinctive 1x1 per-char colors at $5000.
        for (size_t i = 0U; i < 256U; ++i) {
            ram[0x5000U + i] = static_cast<uint8_t>((i % 7U) + 2U);
        }
        std::array<uint8_t, 64> vic { };
        vic[0x11U] = 0x1BU;
        vic[0x18U] = 0x14U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory({ ram }, color_ram, vic, 0x03U, false, QStringLiteral("Wave3ClearColors"));
        QVERIFY(snap.isOk());

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snap.value());
        vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap.value());
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
        cfg.tileOrCharColorRamAddress = 0x5000;
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(session.previewState()->charColors()[1], uint8_t { 3U });

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = false;
        sel.importMap = true;
        sel.importVicColors = true;
        const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.error().detail));
        QCOMPARE(finalized.value()->getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(finalized.value()->charColors()[1], State::TILE_COLORS_DEFAULT);
        QCOMPARE(finalized.value()->tileColors()[1], State::TILE_COLORS_DEFAULT);
    }

    // 4. #42: Lightweight CheckViceMergeBankCapacity & CheckViceMergeMapCapacity helpers.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        QVERIFY(vchar64::CheckViceMergeBankCapacity(target, 0, sel).isOk());
        QVERIFY(!vchar64::CheckViceMergeBankCapacity(target, State::kMaxCharsetBanks, sel).isOk());

        QVERIFY(vchar64::CheckViceMergeMapCapacity(target, QSize(40, 25), vchar64::ViceMapMergeMode::kAddNewMapTab).isOk());
        QVERIFY(!vchar64::CheckViceMergeMapCapacity(target, QSize(0, 10), vchar64::ViceMapMergeMode::kAddNewMapTab).isOk());
        QVERIFY(!vchar64::CheckViceMergeMapCapacity(target, QSize(State::kMaxMapDim + 1, 10), vchar64::ViceMapMergeMode::kReplaceActiveMap).isOk());
    }
}

void TestViceStudio::testPonytailAuditWave5ViceRegressions()
{
    // 1. [#4] RecipeRequiresUnalignedAddresses uses 8 KiB ($2000) alignment and
    //    $E000 cap when pictureRipMode is true, and 2 KiB / $F800 in text modes.
    {
        vchar64::vice::ViceRipConfig cfg;
        cfg.screenRamAddress = 0x0400U;
        cfg.pictureRipMode = true;

        cfg.charsetOrBitmapAddress = 0x2800U;
        QVERIFY(vchar64::vice::RecipeRequiresUnalignedAddresses(cfg));

        cfg.charsetOrBitmapAddress = 0xE000U;
        QVERIFY(!vchar64::vice::RecipeRequiresUnalignedAddresses(cfg));

        cfg.charsetOrBitmapAddress = 0xF000U;
        QVERIFY(vchar64::vice::RecipeRequiresUnalignedAddresses(cfg));

        cfg.charsetOrBitmapAddress = 0xF800U;
        QVERIFY(vchar64::vice::RecipeRequiresUnalignedAddresses(cfg));

        cfg.pictureRipMode = false;
        cfg.charsetOrBitmapAddress = 0xF800U;
        QVERIFY(!vchar64::vice::RecipeRequiresUnalignedAddresses(cfg));
    }

    // 2. [#5] Scrubbing colorRamAddress or screenRamAddress after selecting a
    //    Live-Screen tileset clears carried-over custom map/color overrides and
    //    updates the preview buffers from the new RAM addresses.
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        std::fill(color_ram.begin(), color_ram.end(), uint8_t { 2U });
        // Screen 1 at $0400 holds screen code 4; Screen 2 at $0800 holds screen code 9.
        std::fill_n(ram.begin() + 0x0400, 1000, uint8_t { 4U });
        std::fill_n(ram.begin() + 0x0800, 1000, uint8_t { 9U });
        // Custom Color RAM at $5000 holds color 6.
        std::fill_n(ram.begin() + 0x5000, 1024, uint8_t { 6U });

        std::array<uint8_t, 64> vic { };
        vic[0x11U] = 0x1BU;
        vic[0x18U] = 0x14U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory({ ram }, color_ram, vic, 0x03U, false, QStringLiteral("LiveOverrideScrub"));
        QVERIFY(snap.isOk());

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snap.value());
        vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap.value());
        cfg.mapRamAddress = -1;
        cfg.mapSize = QSize(40, 25);
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        cfg.customMapCellsOverride.assign(1000U, uint16_t { 12U });
        cfg.customMapColorsOverride.assign(1000U, uint8_t { 3U });
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(session.previewState()->getColorFromMap(QPoint(0, 0)), 3);

        // Scrub Color RAM to $5000 while keeping carried-over overrides in config:
        // customMapColorsOverride must clear and preview colors must switch to 6.
        cfg = session.config();
        cfg.colorRamAddress = 0x5000;
        session.setConfig(cfg);
        QVERIFY(session.config().customMapColorsOverride.empty());
        QVERIFY(!session.config().customMapCellsOverride.empty());
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(session.previewState()->getColorFromMap(QPoint(0, 0)), 6);

        // Scrub Screen RAM to $0800 in Live Screen mode:
        // customMapCellsOverride must clear and preview cells must switch to 9.
        cfg = session.config();
        cfg.screenRamAddress = 0x0800U;
        session.setConfig(cfg);
        QVERIFY(session.config().customMapCellsOverride.empty());
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 9);
        QCOMPARE(session.previewState()->getColorFromMap(QPoint(0, 0)), 6);
    }

    // 3. [#6] Merging a One-Per-Tile VICE tileset without a RAM color table
    //    (tileOrCharColorRamAddress == -1) preserves target project's custom charColors.
    {
        std::array<uint8_t, 65536> ram { };
        std::array<uint8_t, 1024> color_ram { };
        // 2x2 Arbitrary tile table at $3000 with 4 tiles.
        ram[0x3000] = 0U;
        ram[0x3001] = 1U;
        ram[0x3002] = 2U;
        ram[0x3003] = 3U;
        std::fill_n(color_ram.begin(), 1000, uint8_t { 7U });

        std::array<uint8_t, 64> vic { };
        vic[0x11U] = 0x1BU;
        vic[0x18U] = 0x14U;
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory({ ram }, color_ram, vic, 0x03U, false, QStringLiteral("PerTileMerge"));
        QVERIFY(snap.isOk());

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snap.value());
        vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap.value());
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        cfg.tileTableAddress = 0x3000U;
        cfg.tileSize = QSize(2, 2);
        cfg.tileCount = 4;
        cfg.tileOrCharColorRamAddress = -1;
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);

        vchar64::ViceMergeSelection sel;
        sel.importCharset = false;
        sel.importTileset = true;
        sel.importMaterials = false;
        sel.importMap = false;
        sel.importVicColors = false;

        const vchar64::ViceMergePayload payload = session.buildFinalizedMergePayload(sel);
        QVERIFY(payload.hasExplicitTileOrCharColors);
        QVERIFY(!payload.tileColors.empty());
        QVERIFY(payload.charColors.empty());

        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        target.setCharColorDirect(3, 5U);
        target.setCharColorDirect(42, 9U);
        target.clearUndoStack();

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(target.charColors()[3], uint8_t { 5U });
        QCOMPARE(target.charColors()[42], uint8_t { 9U });
    }
}

void TestViceStudio::testPonytailAudit1x1PerTileColorsAndVic2ScModule()
{
    // 1. #8: 1x1 Standard snapshot with PER_TILE preserves colors when importTileset == true
    //    (exposed via ImportVICEDialog's "Tileset (1x1)" toggle in both New Project and Merge modes).
    {
        QByteArray ram(65536, '\x00');
        for (int i = 0; i < 256; ++i) {
            ram[0x3000 + i] = static_cast<char>((i % 15) + 1);
        }
        QByteArray c64mem(4 + 65536, '\x00');
        std::memcpy(c64mem.data() + 4, ram.constData(), 65536U);
        QByteArray cia2(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x00');
        cia2[0] = static_cast<char>(0x03U);
        vchar64::vice::VICESnapshotVICII vic2 { };
        vic2.registers[0x11] = 0x1BU;
        vic2.registers[0x16] = 0x08U;
        vic2.registers[0x18] = 0x14U;
        vic2.color_ram[0] = 0x05U;

        QByteArray vsf = MakeViceHeaderPrefix("C64");
        AppendViceModule(vsf, "C64MEM", c64mem);
        AppendViceModule(vsf, "CIA2", cia2);
        AppendViceModule(vsf, "VIC-II", QByteArray(reinterpret_cast<const char*>(&vic2), sizeof(vic2)));

        QBuffer snapshot_buffer(&vsf);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
            = vchar64::vice::ViceSnapshot::loadFromDevice(snapshot_buffer);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.error().detail));
        const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = loaded.value();

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snapshot);
        vchar64::vice::ViceRipConfig config = vchar64::vice::ViceRipSession::makeDefaultConfig(*snapshot);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        config.tileOrCharColorRamAddress = 0x3000;
        session.setConfig(config);
        QVERIFY(session.syncDirtyStages() != 0U);

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.importTileset = true;
        selection.importMap = true;
        selection.importVicColors = true;
        const vchar64::Result<std::unique_ptr<State>> finalized
            = session.buildFinalizedNewProjectState(selection);
        QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.error().detail));
        QCOMPARE(finalized.value()->getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(finalized.value()->tileColors()[5], uint8_t { 6U });
    }

    // 2. #17: VIC-IISC v1.4+ module accepted when >= 1,785 bytes and rejected when truncated.
    {
        QByteArray c64mem(4 + 65536, '\x00');
        QByteArray cia2(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x00');
        cia2[0] = static_cast<char>(0x03U);

        QByteArray valid_vic2sc(1785, '\x00');
        valid_vic2sc[1 + 0x11] = static_cast<char>(0x1BU);
        valid_vic2sc[1 + 0x18] = static_cast<char>(0x14U);
        valid_vic2sc[1 + 0x21] = static_cast<char>(0x06U);
        valid_vic2sc[761 + 0] = static_cast<char>(0x0EU);

        QByteArray valid_vsf = MakeViceHeaderPrefix("C64");
        AppendViceModule(valid_vsf, "C64MEM", c64mem);
        AppendViceModule(valid_vsf, "CIA2", cia2);
        AppendViceModule(valid_vsf, "VIC-IISC", valid_vic2sc);
        QBuffer valid_buffer(&valid_vsf);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> valid_snapshot
            = vchar64::vice::ViceSnapshot::loadFromDevice(valid_buffer);
        QVERIFY2(valid_snapshot.isOk(), qPrintable(valid_snapshot.isOk() ? QString() : valid_snapshot.error().detail));
        QCOMPARE(static_cast<uint8_t>(valid_snapshot.value()->rawVicRegisters()[0x21] & 0x0FU), uint8_t { 6U });
        QCOMPARE(valid_snapshot.value()->colorRam()[0], uint8_t { 0x0EU });

        QByteArray truncated_vsf = MakeViceHeaderPrefix("C64");
        AppendViceModule(truncated_vsf, "C64MEM", c64mem);
        AppendViceModule(truncated_vsf, "CIA2", cia2);
        AppendViceModule(truncated_vsf, "VIC-IISC", QByteArray(1000, '\x00'));
        QBuffer truncated_buffer(&truncated_vsf);
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> truncated_snapshot
            = vchar64::vice::ViceSnapshot::loadFromDevice(truncated_buffer);
        QVERIFY(!truncated_snapshot.isOk());
    }
}

void TestViceStudio::testViceMergeCrossModeAddNewBankAndNewMapTab()
{
    // 1. Build a Text Hi-Res target project (Bank 0, Map 0) and a Bitmap Multicolor VICE payload.
    State target(QString(), QSize(10, 6));
    target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    target.clearUndoStack();

    vchar64::ViceMergePayload bitmap_payload;
    bitmap_payload.isBitmapSource = true;
    bitmap_payload.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
    bitmap_payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    bitmap_payload.primaryCharsetBankName = QStringLiteral("Title Bitmap");
    bitmap_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
    bitmap_payload.charset = State::makeDefaultCharsetBuffer(800);
    bitmap_payload.charset[799U * 8U] = 0xAAU;
    bitmap_payload.mapSize = QSize(40, 25);
    bitmap_payload.mapCells.resize(1000U);
    bitmap_payload.colorCells.resize(1000U);
    bitmap_payload.screenColorCells.resize(1000U);
    for (size_t i = 0U; i < 1000U; ++i) {
        bitmap_payload.mapCells[i] = static_cast<uint16_t>(i % 800U);
        bitmap_payload.colorCells[i] = static_cast<uint8_t>((i + 1U) & 0x0FU);
        bitmap_payload.screenColorCells[i] = static_cast<uint8_t>((0x30U + (i & 0x0FU)) & 0xFFU);
    }

    // In-place compatibility contract stays false for Bitmap <-> Text (preserving existing dialog behavior).
    const vchar64::ViceMergeCompatibility compat = vchar64::CheckViceMergeCompatibility(target, bitmap_payload);
    QVERIFY(!compat.canMergeCharset);
    QVERIFY(!compat.canMergeMap);

    // 2. Negative validation: cross-mode kAddNewBank paired with kReplaceActiveMap must be rejected with zero undo commands.
    {
        vchar64::ViceMergeSelection bad_selection;
        bad_selection.importCharset = true;
        bad_selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        bad_selection.importMap = true;
        bad_selection.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;
        const vchar64::Result<vchar64::ImportReport> rejected
            = vchar64::ApplyViceMergeToState(target, bitmap_payload, bad_selection);
        QVERIFY(!rejected.isOk());
        QCOMPARE(target.getUndoStack()->count(), 0);
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.getMapCount(), 1);
    }

    // 3. Cross-mode merge via kAddNewBank + kAddNewMapTab succeeds atomically with exact screenColorCells and single-undo revert!
    {
        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.newMapName = QStringLiteral("Title Screen");

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, bitmap_payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.mapBankIndex(0), 0);
        QCOMPARE(target.mapBankIndex(1), 1);
        QCOMPARE(target.characterModeForBank(0), State::CHARACTER_MODE_HIRES);
        QCOMPARE(target.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(target.foregroundColorModeForBank(1), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(target.activeCharCountForBank(1), 800);
        QCOMPARE(target.getCharsetBufferForBank(1)[799U * 8U], uint8_t { 0xAAU });
        QCOMPARE(target.screenColorMapAt(0), nullptr);
        QVERIFY(target.screenColorMapAt(1) != nullptr);
        QCOMPARE(*target.screenColorMapAt(1), bitmap_payload.screenColorCells);
        QCOMPARE(target.mapAt(1)[799U], uint16_t { 799U });
        QCOMPARE(target.getUndoStack()->count(), 1);

        // Single undo reverts the entire cross-mode merge cleanly.
        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.getMapCount(), 1);
        QCOMPARE(target.characterModeForBank(0), State::CHARACTER_MODE_HIRES);
        QCOMPARE(target.screenColorMapAt(0), nullptr);
    }

    // 3b. Cross-mode merge with importVicColors = true:
    //     (a) Bitmap MC merged into Text MC updates only $D021 and preserves $D022/$D023/$D024.
    {
        State text_mc_target(QString(), QSize(10, 6));
        text_mc_target.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        text_mc_target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        text_mc_target.setPenColorDirect(State::PEN_BACKGROUND, 0x00U);
        text_mc_target.setPenColorDirect(State::PEN_MULTICOLOR1, 0x03U);
        text_mc_target.setPenColorDirect(State::PEN_MULTICOLOR2, 0x05U);
        text_mc_target.setPenColorDirect(State::PEN_BACKGROUND3, 0x07U);
        text_mc_target.clearUndoStack();

        vchar64::ViceMergePayload bmp_mc_with_vic = bitmap_payload;
        bmp_mc_with_vic.vicBgColors = { 0x02U, 0x09U, 0x0AU, 0x0CU };

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.importVicColors = true;
        selection.newMapName = QStringLiteral("Title Bitmap MC");

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(text_mc_target, bmp_mc_with_vic, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(text_mc_target.getGlobalColorForPen(State::PEN_BACKGROUND), 0x02);
        QCOMPARE(text_mc_target.getGlobalColorForPen(State::PEN_MULTICOLOR1), 0x03);
        QCOMPARE(text_mc_target.getGlobalColorForPen(State::PEN_MULTICOLOR2), 0x05);
        QCOMPARE(text_mc_target.getGlobalColorForPen(State::PEN_BACKGROUND3), 0x07);
        text_mc_target.undo();
        QCOMPARE(text_mc_target.bankCount(), 1);
        QCOMPARE(text_mc_target.getGlobalColorForPen(State::PEN_BACKGROUND), 0x00);

        // Bitmap Hi-Res snapshot merged with importVicColors = true into Text MC must be rejected.
        vchar64::ViceMergePayload bmp_hires_with_vic = bmp_mc_with_vic;
        bmp_hires_with_vic.characterMode = State::CHARACTER_MODE_BITMAP_HIRES;
        const vchar64::Result<vchar64::ImportReport> rejected
            = vchar64::ApplyViceMergeToState(text_mc_target, bmp_hires_with_vic, selection);
        QVERIFY(!rejected.isOk());
        QCOMPARE(text_mc_target.bankCount(), 1);
    }

    // 3c. Cross-mode merge with importVicColors = true:
    //     (b) Text MC snapshot merged into Bitmap Hi-Res project succeeds and applies $D021-$D024.
    {
        State bmp_hires_target(QString(), QSize(40, 25));
        bmp_hires_target.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
        bmp_hires_target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        bmp_hires_target.setPenColorDirect(State::PEN_BACKGROUND, 0x00U);
        bmp_hires_target.setPenColorDirect(State::PEN_MULTICOLOR1, 0x01U);
        bmp_hires_target.setPenColorDirect(State::PEN_MULTICOLOR2, 0x06U);
        bmp_hires_target.setPenColorDirect(State::PEN_BACKGROUND3, 0x02U);
        bmp_hires_target.clearUndoStack();

        vchar64::ViceMergePayload text_mc_payload;
        text_mc_payload.isBitmapSource = false;
        text_mc_payload.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        text_mc_payload.foregroundColorMode = State::FOREGROUND_COLOR_GLOBAL;
        text_mc_payload.primaryCharsetBankName = QStringLiteral("Level Text MC");
        text_mc_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        text_mc_payload.charset = State::makeDefaultCharsetBuffer(256);
        text_mc_payload.mapSize = QSize(10, 6);
        text_mc_payload.mapCells.assign(60U, uint16_t { 5U });
        text_mc_payload.colorCells.assign(60U, uint8_t { 0x0EU });
        text_mc_payload.vicBgColors = { 0x04U, 0x08U, 0x0DU, 0x0EU };

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.importVicColors = true;
        selection.newMapName = QStringLiteral("Level 1");

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(bmp_hires_target, text_mc_payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(bmp_hires_target.bankCount(), 2);
        QCOMPARE(bmp_hires_target.getMapCount(), 2);
        QCOMPARE(bmp_hires_target.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_BACKGROUND), 0x04);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_MULTICOLOR1), 0x08);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_MULTICOLOR2), 0x0D);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_BACKGROUND3), 0x0E);

        bmp_hires_target.undo();
        QCOMPARE(bmp_hires_target.bankCount(), 1);
        QCOMPARE(bmp_hires_target.getMapCount(), 1);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_BACKGROUND), 0x00);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_MULTICOLOR1), 0x01);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_MULTICOLOR2), 0x06);
        QCOMPARE(bmp_hires_target.getGlobalColorForPen(State::PEN_BACKGROUND3), 0x02);
    }

    // 4. ViceRipSession multi-bank finalize populates per-bank characterMode, foregroundColorMode, and tileProperties.
    {
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> seuck_snap
            = MakeSyntheticSeuckSnapshot();
        QVERIFY2(seuck_snap.isOk(), qPrintable(seuck_snap.isOk() ? QString() : seuck_snap.error().detail));

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(seuck_snap.value());
        vchar64::vice::ViceRipConfig config = vchar64::vice::ViceRipSession::makeDefaultConfig(*seuck_snap.value());
        config.charsetOrBitmapAddress = 0xF800U;
        config.tileSize = QSize(2, 2);
        config.tileCount = 32;
        session.setConfig(config);
        session.setExtraCharsetAddresses({ 0x3000U });
        QVERIFY(session.syncDirtyStages() != 0U);

        vchar64::ViceMergeSelection full_sel;
        full_sel.importCharset = true;
        full_sel.importTileset = true;
        full_sel.importMap = true;
        const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(full_sel);
        QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.error().detail));
        const State& ripped = *finalized.value();
        QCOMPARE(ripped.bankCount(), 2);
        QCOMPARE(ripped.characterModeForBank(1), ripped.characterModeForBank(0));
        QCOMPARE(ripped.foregroundColorModeForBank(1), ripped.foregroundColorModeForBank(0));
        QCOMPARE(ripped.tilePropertiesForBank(1), ripped.tilePropertiesForBank(0));
    }
}

void TestViceStudio::testWave3BViceMergeAndSessionRegressions()
{
    auto make_filled_charset = [](uint8_t byte_value) {
        return State::CharsetBuffer(static_cast<size_t>(State::CHAR_BUFFER_SIZE), byte_value);
    };

    // 1. P1-8a: Bitmap Picture Rip Arbitrary kAddNewBank with importTileset = false
    //    validates tileTable and populates the new bank's real {0..999} tileTable.
    {
        State target(QString(), QSize(10, 6));
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        target.clearUndoStack();

        vchar64::ViceMergePayload bitmap_payload;
        bitmap_payload.isBitmapSource = true;
        bitmap_payload.characterMode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        bitmap_payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        bitmap_payload.primaryCharsetBankName = QStringLiteral("Picture Rip $2000");
        bitmap_payload.charset = State::makeDefaultCharsetBuffer(1000);
        bitmap_payload.charset[999U * 8U] = 0x5AU;
        bitmap_payload.tileProperties = State::TileProperties {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            1000,
        };
        bitmap_payload.tileTable.resize(1000U);
        bitmap_payload.mapSize = QSize(40, 25);
        bitmap_payload.mapCells.resize(1000U);
        bitmap_payload.colorCells.assign(1000U, uint8_t { 0x0EU });
        bitmap_payload.screenColorCells.assign(1000U, uint8_t { 0x10U });
        for (size_t cell_index = 0U; cell_index < 1000U; ++cell_index) {
            bitmap_payload.tileTable[cell_index] = static_cast<uint16_t>(cell_index);
            bitmap_payload.mapCells[cell_index] = static_cast<uint16_t>(cell_index);
        }

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        selection.importTileset = false;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.newMapName = QStringLiteral("Bitmap Pic");

        // Negative: Arbitrary Bitmap payload with empty tileTable fails cleanly before macro.
        vchar64::ViceMergePayload invalid_bitmap_payload = bitmap_payload;
        invalid_bitmap_payload.tileTable.clear();
        const vchar64::Result<vchar64::ImportReport> rejected
            = vchar64::ApplyViceMergeToState(target, invalid_bitmap_payload, selection);
        QVERIFY(!rejected.isOk());
        QCOMPARE(target.undoStack()->count(), 0);
        QCOMPARE(target.bankCount(), 1);

        // Positive: valid Arbitrary Bitmap payload populates real {0..999} tileTable.
        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, bitmap_payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 1);
        QCOMPARE(target.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(target.tilePropertiesForBank(1).tileCount, 1000);
        QCOMPARE(target.getTileTableForBank(1).size(), size_t { 1000U });
        QCOMPARE(target.getTileTableForBank(1)[0], uint16_t { 0U });
        QCOMPARE(target.getTileTableForBank(1)[517], uint16_t { 517U });
        QCOMPARE(target.getTileTableForBank(1)[999], uint16_t { 999U });

        target.undo();
        QCOMPARE(target.bankCount(), 1);
        QCOMPARE(target.getMapCount(), 1);

        target.redo();
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.getTileTableForBank(1)[999], uint16_t { 999U });
    }

    // 2. P1-8b: Non-Bitmap kAddNewBank with importTileset = false never leaves an
    //    all-zero Arbitrary tileTable or stamps unimported PER_TILE mode.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        std::vector<uint16_t> bank0_table(16U * 4U, uint16_t { 3U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_table));
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_HIRES;
        payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_TILE;
        payload.charset = make_filled_charset(0x5AU);
        payload.primaryCharsetBankName = QStringLiteral("Font $2000");
        payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 32 };
        payload.tileTable.assign(32U * 4U, uint16_t { 5U });

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kAddNewBank;
        selection.importTileset = false;
        selection.importMap = false;

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 1);
        QCOMPARE(target.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(target.tilePropertiesForBank(1).size, QSize(1, 1));
        QVERIFY(target.getTileTableForBank(1).empty());
        QCOMPARE(target.foregroundColorModeForBank(1), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(target.tilePropertiesForBank(0).layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(target.getTileTableForBank(0)[0], uint16_t { 3U });

        target.undo();
        QCOMPARE(target.bankCount(), 1);
    }

    // 3. P1-9: Map-only kReplaceActiveMap binds active map to primary_bank_index
    //    and clears stale room bank overrides BEFORE painting cells.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        std::vector<uint16_t> bank0_table(16U, uint16_t { 1U });
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            bank0_table));
        const int bank1 = target.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, -1, -1);
        QCOMPARE(bank1, 1);
        target.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 80 });
        State::MapBuffer initial_map(4U * 4U, uint16_t { 5U });
        QVERIFY(target.replaceActiveMapDirect(QSize(4, 4), initial_map, State::ColorMapBuffer(16U, uint8_t { 1U })));
        State::RoomGridConfig room_grid;
        room_grid.enabled = true;
        room_grid.roomSize = QSize(2, 2);
        target.setRoomGridDirect(room_grid);
        target.setRoomBankOverride(0, 0, 0);
        target.setActiveBankIndex(1);
        QCOMPARE(target.mapBankIndex(0), 0);
        QCOMPARE(target.roomBankOverride(0, 0), 0);
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_HIRES;
        payload.tileProperties = target.tilePropertiesForBank(1);
        payload.mapSize = QSize(4, 4);
        payload.mapCells.assign(16U, uint16_t { 65U });
        payload.colorCells.assign(16U, uint8_t { 3U });

        vchar64::ViceMergeSelection selection;
        selection.importCharset = false;
        selection.importTileset = false;
        selection.importMap = true;
        selection.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.mapBankIndex(0), 1);
        QVERIFY(!target.hasRoomBankOverrides(0));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 65);
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(3, 3)), 65);

        target.undo();
        QCOMPARE(target.mapBankIndex(0), 0);
        QCOMPARE(target.roomBankOverride(0, 0), 0);
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 5);

        target.redo();
        QCOMPARE(target.mapBankIndex(0), 1);
        QVERIFY(!target.hasRoomBankOverrides(0));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 65);
    }

    // 4. P2-31: Extra charset banks inherit primary_bank_index's final modes
    //    and Arbitrary tileTable rather than raw payload modes or all-zero tables.
    {
        State target;
        target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        target.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        std::vector<uint16_t> bank0_table(12U * 4U, uint16_t { 0U });
        for (size_t tile_index = 0U; tile_index < 12U; ++tile_index) {
            bank0_table[tile_index * 4U + 0U] = uint16_t { 1U };
            bank0_table[tile_index * 4U + 1U] = uint16_t { 2U };
            bank0_table[tile_index * 4U + 2U] = uint16_t { 3U };
            bank0_table[tile_index * 4U + 3U] = uint16_t { 4U };
        }
        QVERIFY(target.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 12 },
            bank0_table));
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.characterMode = State::CHARACTER_MODE_MULTICOLOR;
        payload.foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
        payload.charset = make_filled_charset(0x66U);
        payload.tileProperties = target.getTileProperties();
        payload.extraCharsetBanks.push_back({ QStringLiteral("extra $3000"), make_filled_charset(0x77U) });

        vchar64::ViceMergeSelection selection;
        selection.importCharset = true;
        selection.charsetMode = vchar64::ViceCharsetMergeMode::kReplaceActiveBank;
        selection.importTileset = false;
        selection.importMap = false;

        const vchar64::Result<vchar64::ImportReport> merged
            = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(merged.isOk(), qPrintable(merged.isOk() ? QString() : merged.error().detail));
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.activeBankIndex(), 0);
        QCOMPARE(target.characterModeForBank(1), State::CHARACTER_MODE_HIRES);
        QCOMPARE(target.foregroundColorModeForBank(1), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(target.tilePropertiesForBank(1), target.tilePropertiesForBank(0));
        QCOMPARE(target.getTileTableForBank(1), target.getTileTableForBank(0));
        QCOMPARE(target.getTileTableForBank(1)[0], uint16_t { 1U });
        QCOMPARE(target.getTileTableForBank(1)[3], uint16_t { 4U });

        target.undo();
        QCOMPARE(target.bankCount(), 1);

        target.redo();
        QCOMPARE(target.bankCount(), 2);
        QCOMPARE(target.getTileTableForBank(1)[3], uint16_t { 4U });
    }

    // 5. P2-34: ViceRipSession::setSnapshot() clears carried-over custom overrides.
    {
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        std::array<uint8_t, 1024> color_ram { };
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters();
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap
            = vchar64::vice::ViceSnapshot::fromRawMemory(
                std::move(banks),
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("OverrideClearTest"));
        QVERIFY(snap.isOk());

        vchar64::vice::ViceRipSession session;
        session.setSnapshot(snap.value());
        vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(*snap.value());
        cfg.customTileTableOverride = { 1U, 2U, 3U, 4U };
        cfg.customMapCellsOverride = { 0U, 1U };
        cfg.customMapColorsOverride = { 5U, 6U };
        session.setConfig(cfg);
        QVERIFY(!session.config().customTileTableOverride.empty());
        QVERIFY(!session.config().customMapCellsOverride.empty());
        QVERIFY(!session.config().customMapColorsOverride.empty());

        session.setSnapshot(snap.value());
        QVERIFY(session.config().customTileTableOverride.empty());
        QVERIFY(session.config().customMapCellsOverride.empty());
        QVERIFY(session.config().customMapColorsOverride.empty());
    }
}

void TestViceStudio::testWave3BViceAnalyzerAndScannerRegressions()
{
    using vchar64::vice::AnalyzeViceSnapshot;
    using vchar64::vice::BitmapDiscovery;
    using vchar64::vice::BuildCharsetSeamLuts;
    using vchar64::vice::CharsetSeamLuts;
    using vchar64::vice::DetectLiveScreenTilesets;
    using vchar64::vice::FindMapsMatchingLiveScreen;
    using vchar64::vice::InferMapLayoutByVisualSeams;
    using vchar64::vice::InferredMapLayout;
    using vchar64::vice::LiveScreenTilesetOutput;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::ReverseMapSearch;
    using vchar64::vice::TilesetDiscovery;
    using vchar64::vice::TilesetSourceKind;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceSceneDiscovery;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceTilesetMode;

    // 1. P1-10: Live kRamTileTable + reverse-lookup map outranks kLiveScreenBlocks.
    {
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        std::array<uint8_t, 65536>& ram = banks[0];
        std::array<uint8_t, 1024> color_ram { };
        color_ram.fill(0x0EU);
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x18U);

        // 10 non-formulaic 2x2 tiles at $5000..$5027 (reuse ratio 240/10 = 24 >= 3.2
        // so DetectLiveScreenTilesets emits BOTH kRamTileTable and kLiveScreenBlocks).
        constexpr uint16_t kTileTableAddress = 0x5000U;
        for (int tile_index = 0; tile_index < 10; ++tile_index) {
            const size_t dst = static_cast<size_t>(kTileTableAddress) + static_cast<size_t>(tile_index) * 4U;
            ram[dst + 0U] = static_cast<uint8_t>(10 + tile_index * 2);
            ram[dst + 1U] = static_cast<uint8_t>(80 + tile_index * 3);
            ram[dst + 2U] = static_cast<uint8_t>(140 + tile_index * 2);
            ram[dst + 3U] = static_cast<uint8_t>(200 + tile_index * 3);
        }

        // 32x20 Row-Major 8-bit map at $6000 bounded by 0xFF guards; top-left 20x12 matches screen $0400.
        constexpr uint16_t kMapAddress = 0x6000U;
        constexpr int kMapWidth = 32;
        constexpr int kMapHeight = 20;
        for (int guard = 0; guard < 16; ++guard) {
            ram[static_cast<size_t>(kMapAddress - 16 + guard)] = 0xFFU;
            ram[static_cast<size_t>(kMapAddress + kMapWidth * kMapHeight + guard)] = 0xFFU;
        }
        for (int map_y = 0; map_y < kMapHeight; ++map_y) {
            for (int map_x = 0; map_x < kMapWidth; ++map_x) {
                const int tile_id = (map_x * 7 + map_y * 13 + ((map_x ^ map_y) * 3)) % 10;
                ram[static_cast<size_t>(kMapAddress + map_y * kMapWidth + map_x)] = static_cast<uint8_t>(tile_id);
                if (map_x < 20 && map_y < 12) {
                    const size_t tile_base = static_cast<size_t>(kTileTableAddress) + static_cast<size_t>(tile_id) * 4U;
                    for (int sub_y = 0; sub_y < 2; ++sub_y) {
                        for (int sub_x = 0; sub_x < 2; ++sub_x) {
                            const int screen_index = (map_y * 2 + sub_y) * 40 + (map_x * 2 + sub_x);
                            ram[static_cast<size_t>(0x0400 + screen_index)]
                                = ram[tile_base + static_cast<size_t>(sub_y * 2 + sub_x)];
                        }
                    }
                }
            }
        }

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snap = ViceSnapshot::fromRawMemory(
            std::move(banks),
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/false,
            QStringLiteral("LiveRamTablePriority"));
        QVERIFY(snap.isOk());

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snap.value(), /*ramBank=*/0);
        QVERIFY(!analysis.wasCanceled);
        QVERIFY(analysis.scenes.size() >= 2U);
        const ViceSceneDiscovery& upgraded = analysis.scenes[1];
        QVERIFY(upgraded.hasTileset);
        QVERIFY(upgraded.hasCustomMap);
        QCOMPARE(upgraded.recipe.config.tilesetMode, ViceTilesetMode::kTileTable);
        QCOMPARE(upgraded.recipe.config.tileTableAddress, kTileTableAddress);
        QCOMPARE(upgraded.recipe.config.mapRamAddress, static_cast<int32_t>(kMapAddress));
        QVERIFY(upgraded.recipe.config.customTileTableOverride.empty());
    }

    // 2. P2-32: InferMapLayoutByVisualSeams stays unconfident when column-major
    //    leads row-major by <= 0.030 even if row-major beats flip-Y by > 0.008.
    {
        std::vector<uint8_t> ram_64k(65536U, 0U);
        // Exact 1bpp glyphs yielding vSeam(0,1)=75, vSeam(1,0)=50, hSeam(0,1)=87, hSeam(1,0)=37.
        constexpr std::array<uint8_t, 8> kGlyph0 { 0x0FU, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x03U };
        constexpr std::array<uint8_t, 8> kGlyph1 { 0x81U, 0x81U, 0x81U, 0x81U, 0x81U, 0x80U, 0x80U, 0x00U };
        std::copy(kGlyph0.begin(), kGlyph0.end(), ram_64k.begin() + 0x2000);
        std::copy(kGlyph1.begin(), kGlyph1.end(), ram_64k.begin() + 0x2008);
        ram_64k[0x3000] = 0U;
        ram_64k[0x3001] = 1U;
        for (int row = 0; row < 10; ++row) {
            for (int col = 0; col < 10; ++col) {
                ram_64k[static_cast<size_t>(0x4000 + row * 10 + col)] = static_cast<uint8_t>(row & 1);
            }
        }
        const std::unique_ptr<CharsetSeamLuts> seam_luts = BuildCharsetSeamLuts(
            ram_64k.data() + 0x2000,
            /*isMulticolor=*/false);
        MapDiscovery map_discovery;
        map_discovery.address = 0x4000U;
        map_discovery.width = 10;
        map_discovery.height = 10;
        map_discovery.byteLength = 100;
        TilesetDiscovery tileset;
        tileset.sourceKind = TilesetSourceKind::kRamTileTable;
        tileset.address = 0x3000U;
        tileset.tileSize = QSize(1, 1);
        tileset.tileCount = 2;

        const InferredMapLayout inferred = InferMapLayoutByVisualSeams(
            ram_64k.data(),
            map_discovery,
            tileset,
            *seam_luts);
        QVERIFY(!inferred.confident);
        QCOMPARE(inferred.margin, 0.0);
    }

    // 3. P2-35: C128 ramBank == 1 dormant scene on Bank 0's active VIC charset
    //    address ($2000) is preserved and no live upgraded scene is forged for Bank 1.
    {
        std::vector<std::array<uint8_t, 65536>> banks(2U);
        std::array<uint8_t, 65536>& bank1 = banks[1];
        std::array<uint8_t, 1024> color_ram { };
        const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x18U);

        // Populate a clean 48-tile 2x2 Linear Formulaic charset at $2000 in Bank 1
        // whose interior seams match 100% under both 1bpp Hi-Res and 2bpp Multicolor.
        for (int tile_index = 0; tile_index < 48; ++tile_index) {
            const unsigned int parity_flip = ((tile_index & 1) != 0) ? 0x0EU : 0x00U;
            const unsigned int left_nibble = (static_cast<unsigned int>(tile_index * 3) & 0x0FU) ^ parity_flip;
            const unsigned int right_nibble = (static_cast<unsigned int>(tile_index * 5) & 0x0FU) ^ parity_flip;
            const uint8_t left_fill = static_cast<uint8_t>(0x03U | (left_nibble << 2U));
            const uint8_t right_fill = static_cast<uint8_t>(0xC0U | (right_nibble << 2U));
            const int top_start = ((tile_index & 1) != 0) ? 5 : 1;
            const int bottom_end = ((tile_index & 1) != 0) ? 2 : 6;
            const int char_tl = tile_index * 4 + 0;
            const int char_tr = tile_index * 4 + 1;
            const int char_bl = tile_index * 4 + 2;
            const int char_br = tile_index * 4 + 3;
            for (int row = 0; row < 8; ++row) {
                bank1[static_cast<size_t>(0x2000 + char_tl * 8 + row)] = (row >= top_start) ? left_fill : uint8_t { 0x00U };
                bank1[static_cast<size_t>(0x2000 + char_tr * 8 + row)] = (row >= top_start) ? right_fill : uint8_t { 0x00U };
                bank1[static_cast<size_t>(0x2000 + char_bl * 8 + row)] = (row <= bottom_end) ? left_fill : uint8_t { 0x00U };
                bank1[static_cast<size_t>(0x2000 + char_br * 8 + row)] = (row <= bottom_end) ? right_fill : uint8_t { 0x00U };
            }
        }

        const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snap = ViceSnapshot::fromRawMemory(
            std::move(banks),
            color_ram,
            vic_registers,
            /*cia2Ora=*/0x03U,
            /*isC128=*/true,
            QStringLiteral("C128Bank1Dormant"));
        QVERIFY(snap.isOk());

        const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snap.value(), /*ramBank=*/1);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.ramBank, 1);
        bool found_bank1_dormant_2000 = false;
        for (const ViceSceneDiscovery& scene : analysis.scenes) {
            QVERIFY(!scene.title.startsWith(QStringLiteral("Live Screen +")));
            QVERIFY(!scene.title.startsWith(QStringLiteral("Live Level +")));
            if (!scene.isLiveVic && scene.hasTileset
                && scene.recipe.config.ramBank == 1
                && scene.recipe.config.charsetOrBitmapAddress == 0x2000U) {
                found_bank1_dormant_2000 = true;
            }
        }
        QVERIFY2(found_bank1_dormant_2000, "Expected Bank 1 dormant scene at $2000 to be preserved");
    }

    // 4. P2-38: Lower-half dormant bitmap ($4000) defaults Screen RAM to non-overlapping
    //    $6000, ignores palette-only and displayed-text clusters, and adopts a valid bitmap cluster.
    {
        auto paint_dormant_bitmap_4000 = [](std::array<uint8_t, 65536>& ram) {
            for (int row = 0; row < 25; ++row) {
                for (int col = 0; col < 40; ++col) {
                    const int cell = row * 40 + col;
                    const uint8_t pattern = static_cast<uint8_t>(((col * 7 + (row / 2) * 3) & 0x7F) | 0x81);
                    for (int pixel_y = 0; pixel_y < 8; ++pixel_y) {
                        const uint8_t row_byte = static_cast<uint8_t>(
                            (pixel_y < 4) ? pattern : static_cast<uint8_t>(pattern ^ 0x01U));
                        ram[static_cast<size_t>(0x4000 + cell * 8 + pixel_y)] = row_byte;
                    }
                }
            }
        };

        // 4a. Default + palette-only + displayed-text clusters in Bank 1 -> stays at $6000.
        {
            std::vector<std::array<uint8_t, 65536>> banks(1U);
            std::array<uint8_t, 65536>& ram = banks[0];
            paint_dormant_bitmap_4000(ram);
            // Palette-only cluster in VIC bank 1 at $0A00 (5 registers).
            constexpr std::array<uint8_t, 25> kPaletteOnlyCluster {
                0xA9U,
                0x02U,
                0x8DU,
                0x00U,
                0xDDU, // LDA #$02; STA $DD00 (bank 1)
                0xA9U,
                0x01U,
                0x8DU,
                0x21U,
                0xD0U,
                0xA9U,
                0x02U,
                0x8DU,
                0x22U,
                0xD0U,
                0xA9U,
                0x03U,
                0x8DU,
                0x23U,
                0xD0U,
                0xA9U,
                0x04U,
                0x8DU,
                0x24U,
                0xD0U,
            };
            std::copy(kPaletteOnlyCluster.begin(), kPaletteOnlyCluster.end(), ram.begin() + 0x0A00);
            // Displayed text-mode cluster in VIC bank 1 at $0B00 (DEN=1, BMM=0, overlapping SR $4400).
            constexpr std::array<uint8_t, 15> kTextCluster {
                0xA9U,
                0x02U,
                0x8DU,
                0x00U,
                0xDDU,
                0xA9U,
                0x1BU,
                0x8DU,
                0x11U,
                0xD0U,
                0xA9U,
                0x14U,
                0x8DU,
                0x18U,
                0xD0U,
            };
            std::copy(kTextCluster.begin(), kTextCluster.end(), ram.begin() + 0x0B00);

            std::array<uint8_t, 1024> color_ram { };
            const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x14U);
            const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snap = ViceSnapshot::fromRawMemory(
                std::move(banks),
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("LowerHalfBitmapDefault"));
            QVERIFY(snap.isOk());

            const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snap.value(), /*ramBank=*/0);
            const BitmapDiscovery* found = nullptr;
            for (const BitmapDiscovery& bitmap : analysis.bitmaps) {
                if (bitmap.address == 0x4000U && !bitmap.isActiveVic) {
                    found = &bitmap;
                    break;
                }
            }
            QVERIFY2(found != nullptr, "Expected dormant lower-half bitmap at $4000");
            QCOMPARE(found->screenRamAddress, uint16_t { 0x6000U });
        }

        // 4b. Palette-only 5-reg cluster plus valid 4-reg bitmap cluster ($6400, MC) -> picks $6400 MC.
        {
            std::vector<std::array<uint8_t, 65536>> banks(1U);
            std::array<uint8_t, 65536>& ram = banks[0];
            paint_dormant_bitmap_4000(ram);
            constexpr std::array<uint8_t, 25> kPaletteOnlyCluster {
                0xA9U,
                0x02U,
                0x8DU,
                0x00U,
                0xDDU,
                0xA9U,
                0x01U,
                0x8DU,
                0x21U,
                0xD0U,
                0xA9U,
                0x02U,
                0x8DU,
                0x22U,
                0xD0U,
                0xA9U,
                0x03U,
                0x8DU,
                0x23U,
                0xD0U,
                0xA9U,
                0x04U,
                0x8DU,
                0x24U,
                0xD0U,
            };
            std::copy(kPaletteOnlyCluster.begin(), kPaletteOnlyCluster.end(), ram.begin() + 0x0A00);
            constexpr std::array<uint8_t, 20> kBitmapCluster {
                0xA9U,
                0x02U,
                0x8DU,
                0x00U,
                0xDDU, // bank 1 ($4000)
                0xA9U,
                0x3BU,
                0x8DU,
                0x11U,
                0xD0U, // BMM=1, DEN=1
                0xA9U,
                0x18U,
                0x8DU,
                0x16U,
                0xD0U, // MCM=1
                0xA9U,
                0x90U,
                0x8DU,
                0x18U,
                0xD0U, // SR=$6400, lower-half bitmap bit 3 = 0
            };
            std::copy(kBitmapCluster.begin(), kBitmapCluster.end(), ram.begin() + 0x0900);

            std::array<uint8_t, 1024> color_ram { };
            const std::array<uint8_t, 64> vic_registers = MakeStandardTextVicRegisters(/*d018=*/0x14U);
            const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snap = ViceSnapshot::fromRawMemory(
                std::move(banks),
                color_ram,
                vic_registers,
                /*cia2Ora=*/0x03U,
                /*isC128=*/false,
                QStringLiteral("LowerHalfBitmapCluster"));
            QVERIFY(snap.isOk());

            const ViceAnalysisResult analysis = AnalyzeViceSnapshot(*snap.value(), /*ramBank=*/0);
            const BitmapDiscovery* found = nullptr;
            for (const BitmapDiscovery& bitmap : analysis.bitmaps) {
                if (bitmap.address == 0x4000U && !bitmap.isActiveVic) {
                    found = &bitmap;
                    break;
                }
            }
            QVERIFY2(found != nullptr, "Expected dormant lower-half bitmap at $4000");
            QCOMPARE(found->screenRamAddress, uint16_t { 0x6400U });
            QVERIFY(found->suggestedMulticolor);
        }
    }

    // 5. P2-40: SearchRamForLiveScreenBlocks rejects windows spanning excluded RAM
    //    and caps tileCount before the next excluded byte.
    {
        std::vector<uint8_t> ram_64k(65536U, 0U);
        std::vector<uint8_t> color_ram(1024U, 1U);
        constexpr uint16_t kScreenAddress = 0x0400U;
        constexpr uint16_t kCharsetAddress = 0x2000U;
        const std::array<std::array<uint8_t, 4>, 4> blocks {
            std::array<uint8_t, 4> { 0x11U, 0x37U, 0x73U, 0xB9U },
            std::array<uint8_t, 4> { 0x22U, 0x5DU, 0x91U, 0xE4U },
            std::array<uint8_t, 4> { 0x33U, 0x6AU, 0xA8U, 0xCFU },
            std::array<uint8_t, 4> { 0x44U, 0x8EU, 0xB2U, 0xF1U },
        };
        for (int ty = 0; ty < 12; ++ty) {
            for (int tx = 0; tx < 20; ++tx) {
                const uint32_t hash = (static_cast<uint32_t>(tx + 1) * 2654435761U)
                    ^ (static_cast<uint32_t>(ty + 1) * 2246822519U);
                const std::array<uint8_t, 4>& block = blocks[static_cast<size_t>((hash >> 24U) & 3U)];
                const size_t row0 = static_cast<size_t>(kScreenAddress) + static_cast<size_t>(ty * 2 * 40 + tx * 2);
                const size_t row1 = static_cast<size_t>(kScreenAddress) + static_cast<size_t>((ty * 2 + 1) * 40 + tx * 2);
                ram_64k[row0] = block[0];
                ram_64k[row0 + 1U] = block[1];
                ram_64k[row1] = block[2];
                ram_64k[row1 + 1U] = block[3];
            }
        }

        // 5a. Two blocks before and two blocks after an excluded hole at $5008 -> rejected.
        std::copy(blocks[0].begin(), blocks[0].end(), ram_64k.begin() + 0x5000);
        std::copy(blocks[1].begin(), blocks[1].end(), ram_64k.begin() + 0x5004);
        std::copy(blocks[2].begin(), blocks[2].end(), ram_64k.begin() + 0x500C);
        std::copy(blocks[3].begin(), blocks[3].end(), ram_64k.begin() + 0x5010);
        const LiveScreenTilesetOutput split_output = DetectLiveScreenTilesets(
            ram_64k.data(),
            color_ram.data(),
            kScreenAddress,
            kCharsetAddress,
            { { static_cast<int>(kCharsetAddress), 2048 }, { 0x5008, 4 } },
            nullptr,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            ReverseMapSearch::kDisabled);
        for (const TilesetDiscovery& tileset : split_output.tilesets) {
            QVERIFY(tileset.sourceKind != TilesetSourceKind::kRamTileTable);
        }

        // 5b. Contiguous 4-tile table at $5000 with excluded range at $5020 -> capped at 8 tiles.
        std::fill_n(ram_64k.begin() + 0x5000, 32, uint8_t { 0U });
        for (size_t tile_index = 0U; tile_index < blocks.size(); ++tile_index) {
            std::copy(
                blocks[tile_index].begin(),
                blocks[tile_index].end(),
                ram_64k.begin() + 0x5000 + static_cast<std::ptrdiff_t>(tile_index * 4U));
        }
        const LiveScreenTilesetOutput capped_output = DetectLiveScreenTilesets(
            ram_64k.data(),
            color_ram.data(),
            kScreenAddress,
            kCharsetAddress,
            { { static_cast<int>(kCharsetAddress), 2048 }, { 0x5020, 256 } },
            nullptr,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            ReverseMapSearch::kDisabled);
        const TilesetDiscovery* ram_tileset = nullptr;
        for (const TilesetDiscovery& tileset : capped_output.tilesets) {
            if (tileset.sourceKind == TilesetSourceKind::kRamTileTable) {
                ram_tileset = &tileset;
                break;
            }
        }
        QVERIFY(ram_tileset != nullptr);
        QCOMPARE(ram_tileset->address, uint16_t { 0x5000U });
        QCOMPARE(ram_tileset->tileCount, 8);
    }

    // 6. P2-43: 3x3 16-col Formulaic sheet wrap at col_in_sheet == 15 is rejected.
    {
        std::vector<uint8_t> ram_64k(65536U, 0U);
        std::vector<uint8_t> color_ram(1024U, 1U);
        constexpr uint16_t kScreenAddress = 0x0400U;
        constexpr uint16_t kCharsetAddress = 0x2000U;
        constexpr std::array<int, 4> kWrappedBases { 15, 63, 111, 159 };
        for (int ty = 0; ty < 8; ++ty) {
            for (int tx = 0; tx < 13; ++tx) {
                const int base_char = kWrappedBases[static_cast<size_t>((tx * 3 + ty * 5) % 4)];
                for (int sub_y = 0; sub_y < 3; ++sub_y) {
                    for (int sub_x = 0; sub_x < 3; ++sub_x) {
                        const int screen_index = (ty * 3 + sub_y) * 40 + (tx * 3 + sub_x);
                        ram_64k[static_cast<size_t>(kScreenAddress) + static_cast<size_t>(screen_index)]
                            = static_cast<uint8_t>(base_char + sub_y * 16 + sub_x);
                    }
                }
            }
        }
        const LiveScreenTilesetOutput output = DetectLiveScreenTilesets(
            ram_64k.data(),
            color_ram.data(),
            kScreenAddress,
            kCharsetAddress,
            { { static_cast<int>(kCharsetAddress), 2048 } },
            nullptr,
            static_cast<uint8_t>(State::CHARACTER_MODE_HIRES),
            ReverseMapSearch::kDisabled);
        for (const TilesetDiscovery& tileset : output.tilesets) {
            QVERIFY(tileset.sourceKind != TilesetSourceKind::kFormulaicCharset);
        }
    }

    // 7. P2-44: ECM wrap-seam camera scoring masks 6-bit glyphs (& 0x3F) so raw
    //    8-bit ECM maps with BG selector bits 6..7 resolve the true column phase.
    {
        std::vector<uint8_t> ram_64k(65536U, 0U);
        std::vector<uint8_t> color_ram(1024U, 0x0EU);
        constexpr uint16_t kCharsetAddress = 0x2000U;
        constexpr uint16_t kScreenAddress = 0x0400U;

        // Populate ONLY 6-bit ECM glyphs 1..12 (leaving glyphs 64..255 all zero):
        // glyphs 1..10 have left=0xFF, right=0xFF; glyph 11 (col 0) has left=0x0F,
        // right=0xFF; glyph 12 (col 47) has left=0xFF, right=0xF0 -> only seam 47->0 drops to 0.
        for (int glyph = 1; glyph <= 10; ++glyph) {
            const uint8_t row_byte = static_cast<uint8_t>(0x81U | ((static_cast<unsigned int>(glyph) & 0x3FU) << 1U));
            std::fill_n(ram_64k.begin() + static_cast<std::ptrdiff_t>(kCharsetAddress) + glyph * 8, 8, row_byte);
        }
        for (int row = 0; row < 8; ++row) {
            ram_64k[static_cast<size_t>(kCharsetAddress + 11 * 8 + row)] = (row < 4) ? uint8_t { 0x81U } : uint8_t { 0x01U };
            ram_64k[static_cast<size_t>(kCharsetAddress + 12 * 8 + row)] = (row < 4) ? uint8_t { 0x80U } : uint8_t { 0x81U };
        }

        // Fill a contiguous 48-column raw 8-bit ECM band (bit 6 set on every cell)
        // across all of $5E00..$663F anchored at phase $6001 ($5E21..$6630),
        // with no zero-padding at boundaries while $5E20 is 16-byte aligned.
        constexpr int kMapStride = 48;
        constexpr int kViewportRow0Address = 0x6001;
        constexpr int kCameraX = 4;
        for (int rel_row = -11; rel_row < 35; ++rel_row) {
            const int row_base = kViewportRow0Address + rel_row * kMapStride;
            const int row_index = rel_row + 11;
            const int row_seed = row_index * 7 + (row_index / 3) * 2 + (row_index / 7);
            for (int col = 0; col < kMapStride; ++col) {
                uint8_t glyph = 0U;
                if (col == 0) {
                    glyph = 11U;
                } else if (col == kMapStride - 1) {
                    glyph = 12U;
                } else {
                    glyph = static_cast<uint8_t>(1 + ((col * 3 + (col / 5) + row_seed) % 10));
                }
                const int address = row_base + col;
                if (address >= 0x5E00 && address < 0x6640) {
                    ram_64k[static_cast<size_t>(address)] = static_cast<uint8_t>(0x40U | glyph);
                }
            }
        }
        // Populate 40x25 live screen from camera X = 4 at row 0 ($6005..).
        for (int row = 0; row < 25; ++row) {
            for (int col = 0; col < 40; ++col) {
                const int src = kViewportRow0Address + row * kMapStride + kCameraX + col;
                ram_64k[static_cast<size_t>(kScreenAddress + row * 40 + col)] = ram_64k[static_cast<size_t>(src)];
            }
        }

        ViceRipConfig config;
        config.charsetOrBitmapAddress = kCharsetAddress;
        config.screenRamAddress = kScreenAddress;
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        config.tilesetMode = ViceTilesetMode::kStandard1x1;

        const std::vector<MapDiscovery> maps = FindMapsMatchingLiveScreen(
            ram_64k.data(),
            color_ram.data(),
            config,
            { { 0x0800, 0x5600 }, { 0x6640, 0x99C0 } },
            nullptr,
            4);
        QVERIFY(!maps.empty());
        QCOMPARE(maps[0].width, kMapStride);
        QCOMPARE(static_cast<int>(maps[0].address), 0x5E21);
    }
}

QTEST_GUILESS_MAIN(TestViceStudio)
#include "tst_vice_studio.moc"
