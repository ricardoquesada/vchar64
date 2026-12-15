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
// Covers all 7 golden C64/C128 .vsf fixtures, C128 2-bank (128 KiB) & 4-bank
// (256 KiB) parsing, ViceSnapshot::fromRawMemory(), adversarial binary .vsf
// hardening, modular ripping modes, versioned v1/v2 ViceRipRecipe JSON codecs,
// cancelable map candidate scanning, and atomic undoable incremental merging
// including cropped entity coordinate preservation.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QtEndian>
#include <QtTest>

#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "core/tileatlascache.h"
#include "palette.h"
#include "state.h"
#include "test_helpers.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"

namespace {

using vchar64::test::SourcePath;

// Random-access QIODevice backed by a QByteArray that counts exact bytes read so
// zero-length module loop guards remain deterministic regardless of CI jitter.
class CountingBufferDevice final : public QIODevice {
public:
    explicit CountingBufferDevice(const QByteArray& data)
        : _data(data)
    {
    }

    bool isSequential() const override { return false; }
    qint64 size() const override { return _data.size(); }
    [[nodiscard]] qint64 bytesRead() const noexcept { return _bytesRead; }

protected:
    qint64 readData(char* dst, qint64 max_len) override
    {
        const qint64 cur = pos();
        if (cur >= _data.size() || max_len <= 0) {
            return 0;
        }
        const qint64 to_read = std::min(_data.size() - cur, max_len);
        std::memcpy(dst, _data.constData() + cur, static_cast<size_t>(to_read));
        _bytesRead += to_read;
        return to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray _data;
    qint64 _bytesRead = 0;
};

[[nodiscard]] QByteArray MakeViceHeaderPrefix(const char* machine)
{
    vchar64::vice::VICESnapshotHeader hdr { };
    std::memcpy(hdr.id, "VICE Snapshot File\032", sizeof(hdr.id));
    hdr.major = 1U;
    hdr.minor = 1U;
    std::strncpy(hdr.machine, machine, sizeof(hdr.machine) - 1U);
    return QByteArray(reinterpret_cast<const char*>(&hdr), static_cast<qsizetype>(sizeof(hdr)));
}

void AppendViceModule(
    QByteArray& dst,
    const char* name,
    const QByteArray& payload,
    uint32_t length_override = 0U)
{
    vchar64::vice::VICESnapshotModule mod { };
    std::strncpy(mod.moduleName, name, sizeof(mod.moduleName) - 1U);
    const uint32_t total_len = (length_override > 0U)
        ? length_override
        : static_cast<uint32_t>(sizeof(mod) + static_cast<size_t>(payload.size()));
    mod.length = qToLittleEndian<quint32>(total_len);
    dst.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
    dst.append(payload);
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
    void testParseViceSnapshotTruncatedSecondModuleLeavesOutputsUnchanged();
    void testViceSnapshotBoundaryAndErrorCases();
    void testViceSnapshotBitmapD018AddressingAndInfoAtomicity();
    void testViceRipOnePerTileGuessedColorsAndSpriteMeta();

    // Migrated from tst_tier3_features.cpp (7 slots)
    void testViceSnapshotRipperModes();
    void testViceMergeFilterAndSpriteBankOperations();
    void testViceMergeCompatibilityMatrix();
    void testApplyViceMergeToStateEndToEndAndUndoRedo();
    void testViceRamboFullAssetRipAndMapScanner();
    void testViceExtendedTileMapColorsAndMaterialsRip();
    void testViceMergeTilesetMaterialsAndMapSingleUndo();

    // New Milestone 1 vchar64_vice foundation tests
    void testViceSnapshotC128MultiBankAndFromRawMemory();
    void testViceMergePreservePreprojectedEntityCoordsAndMapScanCancel();
    void testViceRipRecipeV1V2SerializationAndAdversarialJson();

    // New Milestone 2 Smart RAM Analyzer & Incremental Engine tests
    void testViceMemoryAnalyzerSevenSnapshotAccuracyMatrix();
    void testViceMemoryAnalyzerAdversarialAndCancellation();
    void testViceRipSessionDirtyStagesCacheIsolationAndOracle();
    void testViceRipSessionMapCropFinalizationAndEntities();

    // New Milestone 5 Starter Recipe verification
    void testStarterRecipeRamboGameplay();

    // Round 1 Refactor regression tests (Findings 1 & 2)
    void testLiveScreenRamIgnoresCustomMapLayoutAnd16Bit();
    void testBuildFinalizedNewProjectStateHonorsImportTilesetFalse();

    // Phase 6 Ponytail Audit regression tests (Findings #1, #7, #11)
    void testPonytailAuditRegressions();
};

void TestViceStudio::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    QVERIFY(QDir(QStringLiteral(SOURCE_DIR)).exists());
}

void TestViceStudio::testGoldenViceSnapshotC64AndC128Corpus()
{
    const std::array<QString, 7> kSnapshots = {
        QStringLiteral("tests/bluemax.vsf"),
        QStringLiteral("tests/boulder_dash.vsf"),
        QStringLiteral("tests/rambo.vsf"),
        QStringLiteral("tests/seuck_game.vsf"),
        QStringLiteral("tests/super-mario-vice3.6.vsf"),
        QStringLiteral("tests/world_cup_carnival.vsf"),
        QStringLiteral("tests/the_race_128_vice3.vsf"),
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };

    for (const QString& rel_path : kSnapshots) {
        const QString full_path = SourcePath(rel_path);
        QVERIFY2(QFileInfo::exists(full_path), qPrintable(full_path));

        ram64k->fill(0U);
        color_ram.fill(0xFFU);
        vic_regs.fill(0U);
        uint16_t charset_addr = 0xFFFFU;
        uint16_t screen_addr = 0xFFFFU;
        vchar64::vice::ViceSnapshotInfo info { };

        const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::ParseViceSnapshotToBuffers(
            full_path,
            ram64k->data(),
            &charset_addr,
            &screen_addr,
            color_ram.data(),
            vic_regs.data(),
            &info);
        QVERIFY2(res.isOk(), qPrintable(QStringLiteral("%1: %2").arg(rel_path, res.isOk() ? QString() : res.error().detail)));

        const bool has_non_zero_ram = std::any_of(
            ram64k->begin(),
            ram64k->end(),
            [](uint8_t b) { return b != 0U; });
        QVERIFY(has_non_zero_ram);
        QCOMPARE(charset_addr % 2048U, 0U);
        QCOMPARE(screen_addr % 1024U, 0U);
        for (const uint8_t nibble : color_ram) {
            QVERIFY(nibble <= 0x0FU);
        }

        const bool expected_seuck = rel_path.endsWith(QStringLiteral("seuck_game.vsf"));
        const bool expected_c128 = rel_path.endsWith(QStringLiteral("the_race_128_vice3.vsf"));
        QVERIFY(info.vicBank <= 3U);
        QCOMPARE(info.detectedBitmapMode, false);
        QCOMPARE(info.isSeuck, expected_seuck);
        QCOMPARE(info.isC128, expected_c128);
        QCOMPARE(info.detectedCharsetAddress, charset_addr);
        QCOMPARE(info.detectedScreenRamAddress, screen_addr);

        if (expected_seuck) {
            QCOMPARE(charset_addr, static_cast<uint16_t>(0xF800U));
            QCOMPARE(screen_addr, static_cast<uint16_t>(0xEC00U));
        }

        // Also validate immutable ViceSnapshot::loadFromFile() parity.
        const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> snap_res
            = vchar64::vice::ViceSnapshot::loadFromFile(full_path);
        QVERIFY2(snap_res.isOk(), qPrintable(snap_res.isOk() ? QString() : snap_res.errorMessage()));
        const vchar64::vice::ViceSnapshot& snap = *snap_res.value();
        QCOMPARE(snap.isLiveCapture(), false);
        QCOMPARE(snap.sourceLabel(), full_path);
        QCOMPARE(snap.info().isC128, expected_c128);
        QCOMPARE(snap.info().isSeuck, expected_seuck);
        QCOMPARE(std::memcmp(snap.ramBankData(0), ram64k->data(), 65536U), 0);
        QCOMPARE(std::memcmp(snap.colorRam().data(), color_ram.data(), 1024U), 0);
        QCOMPARE(std::memcmp(snap.rawVicRegisters().data(), vic_regs.data(), 64U), 0);
    }
}

void TestViceStudio::testViceSnapshotEcmD011D016D024Extraction()
{
    // Migrated from tst_stateimport.cpp:1564-1619 (section 4 of testVChar64V4EcmImportAndValidation).
    QByteArray snap = MakeViceHeaderPrefix("C64");

    auto c64mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
    std::memset(c64mem.get(), 0, sizeof(*c64mem));
    AppendViceModule(
        snap,
        "C64MEM",
        QByteArray(reinterpret_cast<const char*>(c64mem.get()), static_cast<qsizetype>(sizeof(*c64mem))));

    vchar64::vice::VICESnapshotCIA2 cia2 { };
    cia2.ora = 0x03U;
    AppendViceModule(
        snap,
        "CIA2",
        QByteArray(reinterpret_cast<const char*>(&cia2), static_cast<qsizetype>(sizeof(cia2))));

    vchar64::vice::VICESnapshotVICII vic2 { };
    vic2.registers[0x11] = 0x5BU;
    vic2.registers[0x16] = 0x08U;
    vic2.registers[0x18] = 0x14U;
    vic2.registers[0x24] = 0x0AU;
    AppendViceModule(
        snap,
        "VIC-II",
        QByteArray(reinterpret_cast<const char*>(&vic2), static_cast<qsizetype>(sizeof(vic2))));

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t charset_addr = 0U;
    uint16_t screen_addr = 0U;

    QBuffer buf(&snap);
    const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::ParseViceSnapshotToBuffers(
        buf,
        ram64k->data(),
        &charset_addr,
        &screen_addr,
        color_ram.data(),
        vic_regs.data());
    QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
    QCOMPARE(vic_regs[0x11], static_cast<uint8_t>(0x5BU));
    QCOMPARE(vic_regs[0x16], static_cast<uint8_t>(0x08U));
    QCOMPARE(vic_regs[0x24], static_cast<uint8_t>(0x0AU));
}

void TestViceStudio::testViceSnapshotZeroModuleLengthInfiniteLoopRegression()
{
    auto build_snapshot_prefix = []() {
        QByteArray out = MakeViceHeaderPrefix("C64");
        vchar64::vice::VICESnapshotVersion ver { };
        static constexpr char kVerMagic[13] = {
            'V', 'I', 'C', 'E', ' ', 'V', 'e', 'r', 's', 'i', 'o', 'n', '\032'
        };
        std::memcpy(ver.id, kVerMagic, sizeof(kVerMagic));
        out.append(reinterpret_cast<const char*>(&ver), static_cast<qsizetype>(sizeof(ver)));
        return out;
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t charset_addr = 0U;
    uint16_t screen_addr = 0U;

    // 1. Module length = 0 (infinite-loop regression) and module length = 21 (< 22-byte header).
    for (const uint32_t bad_len : { 0U, 21U }) {
        QByteArray snap = build_snapshot_prefix();
        vchar64::vice::VICESnapshotModule mod { };
        std::memcpy(mod.moduleName, "UNKNOWN", 8);
        mod.length = qToLittleEndian<quint32>(bad_len);
        snap.append(reinterpret_cast<const char*>(&mod), static_cast<qsizetype>(sizeof(mod)));
        snap.append(64, '\x00');

        CountingBufferDevice dev(snap);
        const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::ParseViceSnapshotToBuffers(
            dev,
            ram64k->data(),
            &charset_addr,
            &screen_addr,
            color_ram.data(),
            vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
        // Header + optional version peek + single corrupt module header (no loop).
        QVERIFY(dev.bytesRead() <= static_cast<qint64>(snap.size()));
    }

    // 2. Truncated C64MEM module (declares 22 + 32 bytes instead of 65,540 bytes).
    {
        QByteArray snap = build_snapshot_prefix();
        AppendViceModule(snap, "C64MEM", QByteArray(32, '\x00'));
        AppendViceModule(snap, "CIA2", QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x00'));
        AppendViceModule(snap, "VIC-II", QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00'));

        QBuffer buf(&snap);
        const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf,
            ram64k->data(),
            &charset_addr,
            &screen_addr,
            color_ram.data(),
            vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
}

void TestViceStudio::testParseViceSnapshotTruncatedSecondModuleLeavesOutputsUnchanged()
{
    QByteArray snap = MakeViceHeaderPrefix("C64");

    // 1. Valid C64MEM module filled with 0x55 so any premature write would be detectable.
    AppendViceModule(
        snap,
        "C64MEM",
        QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x55'));

    // 2. Valid CIA2 module followed by a truncated VIC-II module (too small).
    AppendViceModule(
        snap,
        "CIA2",
        QByteArray(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x03'));
    AppendViceModule(snap, "VIC-II", QByteArray(16, '\x11'));

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    ram64k->fill(0xAAU);
    std::array<uint8_t, 1024> color_ram { };
    color_ram.fill(0x0CU);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs.fill(0x77U);
    uint16_t charset_addr = 0x2000U;
    uint16_t screen_addr = 0x0400U;

    QBuffer buf(&snap);
    const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::ParseViceSnapshotToBuffers(
        buf,
        ram64k->data(),
        &charset_addr,
        &screen_addr,
        color_ram.data(),
        vic_regs.data());
    QVERIFY(!res.isOk());
    QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);

    // Every caller output buffer/value must remain untouched on failure.
    QCOMPARE(charset_addr, uint16_t { 0x2000U });
    QCOMPARE(screen_addr, uint16_t { 0x0400U });
    QVERIFY(std::all_of(ram64k->begin(), ram64k->end(), [](uint8_t b) { return b == 0xAAU; }));
    QVERIFY(std::all_of(color_ram.begin(), color_ram.end(), [](uint8_t b) { return b == 0x0CU; }));
    QVERIFY(std::all_of(vic_regs.begin(), vic_regs.end(), [](uint8_t b) { return b == 0x77U; }));
}

void TestViceStudio::testViceSnapshotBoundaryAndErrorCases()
{
    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t charset_addr = 0U;
    uint16_t screen_addr = 0U;

    // 1. Null output pointer guards return InvalidDimensions.
    {
        QByteArray dummy = MakeViceHeaderPrefix("C64");
        QBuffer buf(&dummy);
        const auto res1 = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, nullptr, &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res1.isOk());
        QCOMPARE(res1.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res2 = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), nullptr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res2.isOk());
        QCOMPARE(res2.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res3 = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, nullptr, color_ram.data(), vic_regs.data());
        QVERIFY(!res3.isOk());
        QCOMPARE(res3.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res4 = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, nullptr, vic_regs.data());
        QVERIFY(!res4.isOk());
        QCOMPARE(res4.error().code, vchar64::ErrorCode::InvalidDimensions);

        const auto res5 = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), nullptr);
        QVERIFY(!res5.isOk());
        QCOMPARE(res5.error().code, vchar64::ErrorCode::InvalidDimensions);
    }

    // Build reusable valid C64MEM and VIC-II payloads.
    const QByteArray c64mem_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x2A');
    QByteArray vic2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00');
    {
        vchar64::vice::VICESnapshotVICII vic { };
        vic.registers[0x18] = 0x14U; // Screen = bank + $0400, Charset = bank + $1000
        vic.color_ram[0] = 0xFEU; // Must be masked to 0x0E
        std::memcpy(vic2_payload.data(), &vic, sizeof(vic));
    }

    // 2. CIA2 v1.0 exact minimum payload (sizeof(VICESnapshotCIA2) - 4) accepted; 1 byte shorter rejected.
    constexpr size_t kMinCia2Bytes = sizeof(vchar64::vice::VICESnapshotCIA2) - 4U;
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        QByteArray cia2_v10(static_cast<qsizetype>(kMinCia2Bytes), '\x00');
        cia2_v10[0] = static_cast<char>(0x02U); // VIC bank 1 -> base $4000
        AppendViceModule(snap, "CIA2", cia2_v10);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x5000U));
        QCOMPARE(screen_addr, static_cast<uint16_t>(0x4400U));
        QCOMPARE(color_ram[0], static_cast<uint8_t>(0x0EU));
        QCOMPARE((*ram64k)[0], static_cast<uint8_t>(0x2AU));
    }
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        const QByteArray cia2_short(static_cast<qsizetype>(kMinCia2Bytes - 1U), '\x00');
        AppendViceModule(snap, "CIA2", cia2_short);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 3. Truncated C128MEM module rejected.
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C128MEM", QByteArray(64, '\x00'));
        AppendViceModule(snap, "CIA2", QByteArray(static_cast<qsizetype>(kMinCia2Bytes), '\x00'));
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 4. Module declaring length past EOF rejected.
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "UNKNOWN", QByteArray(16, '\x00'), 4096U);

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }

    // 5. Missing CIA2 or missing VIC-II module rejected.
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
    }
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        AppendViceModule(snap, "CIA2", QByteArray(static_cast<qsizetype>(kMinCia2Bytes), '\x00'));

        QBuffer buf(&snap);
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data());
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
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
        QByteArray snap = MakeViceHeaderPrefix(use_c128 ? "C128" : "C64");
        if (use_c128) {
            auto mem = std::make_unique<vchar64::vice::VICESnapshotC128Mem>();
            std::memset(mem.get(), 0, sizeof(*mem));
            if (plant_seuck) {
                static constexpr char kSig[] = "PRESS FIRE TO COMMENCE SUPADEATH";
                std::memcpy(&mem->ram[0x3FDC], kSig, sizeof(kSig) - 1U);
            }
            const QByteArray payload(
                reinterpret_cast<const char*>(mem.get()),
                static_cast<qsizetype>(sizeof(*mem)));
            AppendViceModule(snap, "C128MEM", payload);
        } else {
            auto mem = std::make_unique<vchar64::vice::VICESnapshotC64Mem>();
            std::memset(mem.get(), 0, sizeof(*mem));
            if (plant_seuck) {
                static constexpr char kSig[] = "PRESS FIRE TO COMMENCE SUPADEATH";
                std::memcpy(&mem->ram[0x3FDC], kSig, sizeof(kSig) - 1U);
            }
            const QByteArray payload(
                reinterpret_cast<const char*>(mem.get()),
                static_cast<qsizetype>(sizeof(*mem)));
            AppendViceModule(snap, "C64MEM", payload);
        }

        vchar64::vice::VICESnapshotCIA2 cia2 { };
        cia2.ora = cia2_ora;
        AppendViceModule(
            snap,
            "CIA2",
            QByteArray(reinterpret_cast<const char*>(&cia2), static_cast<qsizetype>(sizeof(cia2))));

        vchar64::vice::VICESnapshotVICII vic2 { };
        vic2.registers[0x11] = d011;
        vic2.registers[0x16] = d016;
        vic2.registers[0x18] = d018;
        AppendViceModule(
            snap,
            "VIC-II",
            QByteArray(reinterpret_cast<const char*>(&vic2), static_cast<qsizetype>(sizeof(vic2))));
        return snap;
    };

    auto ram64k = std::make_unique<std::array<uint8_t, 65536>>();
    std::array<uint8_t, 1024> color_ram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t charset_addr = 0U;
    uint16_t screen_addr = 0U;

    // 1a. VIC Bank 0 Bitmap Hi-Res ($D011=$3B, $D016=$08, $D018=$12 -> bitmap $0000, NOT legacy $0800).
    {
        QByteArray snap = build_snapshot(false, 0x03U, 0x3BU, 0x08U, 0x12U, false);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo info { };
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(info.isC128, false);
        QCOMPARE(info.isSeuck, false);
        QCOMPARE(info.vicBank, static_cast<uint8_t>(0U));
        QCOMPARE(info.detectedBitmapMode, true);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES));
        QCOMPARE(info.detectedBitmapAddress, static_cast<uint16_t>(0x0000U));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x0000U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x0800U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x0400U));
        QCOMPARE(screen_addr, static_cast<uint16_t>(0x0400U));
    }

    // 1b. VIC Bank 0 Bitmap Multicolor ($D011=$3B, $D016=$18, $D018=$1C -> bitmap $2000, NOT legacy $3000).
    {
        QByteArray snap = build_snapshot(false, 0x03U, 0x3BU, 0x18U, 0x1CU, false);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo info { };
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(info.detectedBitmapMode, true);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(info.detectedBitmapAddress, static_cast<uint16_t>(0x2000U));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x2000U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x3000U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0x0400U));
    }

    // 1c. VIC Bank 1 (CIA2.ora=$02, base $4000): $D018=$12 -> $4000, $D018=$1C -> $6000.
    {
        QByteArray snap_low = build_snapshot(false, 0x02U, 0x3BU, 0x08U, 0x12U, false);
        QBuffer buf_low(&snap_low);
        vchar64::vice::ViceSnapshotInfo info_low { };
        const auto res_low = vchar64::vice::ParseViceSnapshotToBuffers(
            buf_low, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info_low);
        QVERIFY(res_low.isOk());
        QCOMPARE(info_low.vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(info_low.detectedBitmapAddress, static_cast<uint16_t>(0x4000U));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x4000U));
        QCOMPARE(info_low.detectedCharsetAddress, static_cast<uint16_t>(0x4800U));
        QCOMPARE(info_low.detectedScreenRamAddress, static_cast<uint16_t>(0x4400U));

        QByteArray snap_high = build_snapshot(false, 0x02U, 0x3BU, 0x18U, 0x1CU, false);
        QBuffer buf_high(&snap_high);
        vchar64::vice::ViceSnapshotInfo info_high { };
        const auto res_high = vchar64::vice::ParseViceSnapshotToBuffers(
            buf_high, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info_high);
        QVERIFY(res_high.isOk());
        QCOMPARE(info_high.vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(info_high.detectedBitmapAddress, static_cast<uint16_t>(0x6000U));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x6000U));
    }

    // 1d. Invalid VIC-II BMM=1 && ECM=1 ($D011=$7B, $D018=$1C) -> ECM mode, charset math ($3000), not bitmap ($2000).
    {
        QByteArray snap = build_snapshot(false, 0x03U, 0x7BU, 0x08U, 0x1CU, false);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo info { };
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info);
        QVERIFY(res.isOk());
        QCOMPARE(info.detectedBitmapMode, false);
        QCOMPARE(info.detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
        QCOMPARE(charset_addr, static_cast<uint16_t>(0x3000U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0x3000U));
    }

    // 1e. SEUCK signature precedence overrides BMM=1 addresses ($F800 / $EC00).
    {
        QByteArray snap = build_snapshot(false, 0x03U, 0x3BU, 0x18U, 0x1CU, true);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo info { };
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &info);
        QVERIFY(res.isOk());
        QCOMPARE(info.isSeuck, true);
        QCOMPARE(charset_addr, static_cast<uint16_t>(0xF800U));
        QCOMPARE(screen_addr, static_cast<uint16_t>(0xEC00U));
        QCOMPARE(info.detectedCharsetAddress, static_cast<uint16_t>(0xF800U));
        QCOMPARE(info.detectedScreenRamAddress, static_cast<uint16_t>(0xEC00U));
    }

    // 2. isC128 precedence: C128MEM only -> true; C64MEM -> false.
    {
        QByteArray c128_snap = build_snapshot(true, 0x03U, 0x1BU, 0x08U, 0x14U, false);
        QBuffer c128_buf(&c128_snap);
        vchar64::vice::ViceSnapshotInfo c128_info { };
        const auto c128_res = vchar64::vice::ParseViceSnapshotToBuffers(
            c128_buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &c128_info);
        QVERIFY(c128_res.isOk());
        QCOMPARE(c128_info.isC128, true);

        QByteArray c64_snap = build_snapshot(false, 0x03U, 0x1BU, 0x08U, 0x14U, false);
        QBuffer c64_buf(&c64_snap);
        vchar64::vice::ViceSnapshotInfo c64_info { };
        const auto c64_res = vchar64::vice::ParseViceSnapshotToBuffers(
            c64_buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &c64_info);
        QVERIFY(c64_res.isOk());
        QCOMPARE(c64_info.isC128, false);
    }

    // 3. Atomic failure invariance: ViceSnapshotInfo sentinel must stay untouched on every error path.
    auto make_sentinel = []() {
        vchar64::vice::ViceSnapshotInfo s { };
        s.isC128 = true;
        s.isSeuck = true;
        s.vicBank = 3U;
        s.detectedCharsetAddress = 0xBEEFU;
        s.detectedBitmapAddress = 0xCAFEU;
        s.detectedScreenRamAddress = 0xDEADU;
        s.detectedVideoMode = 4U;
        s.detectedBitmapMode = true;
        return s;
    };
    auto assert_sentinel_unchanged = [](const vchar64::vice::ViceSnapshotInfo& actual) {
        QCOMPARE(actual.isC128, true);
        QCOMPARE(actual.isSeuck, true);
        QCOMPARE(actual.vicBank, static_cast<uint8_t>(3U));
        QCOMPARE(actual.detectedCharsetAddress, static_cast<uint16_t>(0xBEEFU));
        QCOMPARE(actual.detectedBitmapAddress, static_cast<uint16_t>(0xCAFEU));
        QCOMPARE(actual.detectedScreenRamAddress, static_cast<uint16_t>(0xDEADU));
        QCOMPARE(actual.detectedVideoMode, static_cast<uint8_t>(4U));
        QCOMPARE(actual.detectedBitmapMode, true);
    };

    const QByteArray c64mem_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotC64Mem)), '\x11');
    const QByteArray cia2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotCIA2)), '\x03');
    const QByteArray vic2_payload(static_cast<qsizetype>(sizeof(vchar64::vice::VICESnapshotVICII)), '\x00');

    // (a) Valid C64MEM + CIA2 followed by truncated VIC-II module.
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        AppendViceModule(snap, "CIA2", cia2_payload);
        AppendViceModule(snap, "VIC-II", QByteArray(16, '\x22'));
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo sentinel = make_sentinel();
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &sentinel);
        QVERIFY(!res.isOk());
        assert_sentinel_unchanged(sentinel);
    }

    // (b) Missing CIA2 module.
    {
        QByteArray snap = MakeViceHeaderPrefix("C64");
        AppendViceModule(snap, "C64MEM", c64mem_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo sentinel = make_sentinel();
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &sentinel);
        QVERIFY(!res.isOk());
        assert_sentinel_unchanged(sentinel);
    }

    // (c) Truncated C128MEM module.
    {
        QByteArray snap = MakeViceHeaderPrefix("C128");
        AppendViceModule(snap, "C128MEM", QByteArray(64, '\x00'));
        AppendViceModule(snap, "CIA2", cia2_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo sentinel = make_sentinel();
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, ram64k->data(), &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &sentinel);
        QVERIFY(!res.isOk());
        assert_sentinel_unchanged(sentinel);
    }

    // (d) Null buffer64k pointer.
    {
        QByteArray snap = build_snapshot(false, 0x03U, 0x1BU, 0x08U, 0x14U, false);
        QBuffer buf(&snap);
        vchar64::vice::ViceSnapshotInfo sentinel = make_sentinel();
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            buf, nullptr, &charset_addr, &screen_addr, color_ram.data(), vic_regs.data(), &sentinel);
        QVERIFY(!res.isOk());
        assert_sentinel_unchanged(sentinel);
    }

    // (e) Nonexistent file path via const QString& overload.
    {
        vchar64::vice::ViceSnapshotInfo sentinel = make_sentinel();
        const auto res = vchar64::vice::ParseViceSnapshotToBuffers(
            QStringLiteral("/nonexistent/vchar64_missing_snapshot.vsf"),
            ram64k->data(),
            &charset_addr,
            &screen_addr,
            color_ram.data(),
            vic_regs.data(),
            &sentinel);
        QVERIFY(!res.isOk());
        assert_sentinel_unchanged(sentinel);
    }
}

void TestViceStudio::testViceRipOnePerTileGuessedColorsAndSpriteMeta()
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

        vchar64::vice::ViceRipConfig cfg;
        cfg.charsetOrBitmapAddress = 0x1235U;
        cfg.screenRamAddress = static_cast<uint16_t>(kScreenAddr);
        cfg.colorRamAddress = static_cast<int32_t>(kColorAddr);
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        cfg.mapSize = QSize(40, 25);

        State st;
        const auto res = vchar64::vice::RipFromViceSnapshot(st, ram->data(), color_ram.data(), vic_regs.data(), cfg);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(st.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(st.tileColors()[7], static_cast<uint8_t>(0x05U));
        QCOMPARE(st.tileColors()[42], static_cast<uint8_t>(0x0AU));
        QCOMPARE(st.tileColors()[99], State::TILE_COLORS_DEFAULT);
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

        vchar64::vice::ViceRipConfig cfg;
        cfg.charsetOrBitmapAddress = 0x2000U;
        cfg.screenRamAddress = static_cast<uint16_t>(kScreenAddr);
        cfg.colorRamAddress = -1;
        cfg.useTileTable = true;
        cfg.tileTableAddress = 0x3000U;
        cfg.tileSize = QSize(2, 2);
        cfg.tileCount = 16;
        cfg.mapSize = QSize(20, 12);
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);

        State st;
        const auto res = vchar64::vice::RipFromViceSnapshot(st, ram->data(), color_ram.data(), vic_regs.data(), cfg);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        QCOMPARE(st.maxTiles(), 16);
        QCOMPARE(st.tileColors().size(), static_cast<size_t>(State::kMaxArbitraryTiles));
        QCOMPARE(st.tileColors()[3], static_cast<uint8_t>(0x0EU));
        QCOMPARE(st.map()[1], static_cast<uint16_t>(0U));
        QCOMPARE(st.map()[2], static_cast<uint16_t>(0U));
        QCOMPARE(st.map()[3], static_cast<uint16_t>(0U));
    }

    // 2. ViceRipConfig::autoPairSpriteOverlays flag (true vs false) with entity placement.
    {
        ram->fill(0U);
        vic_regs.fill(0U);
        vic_regs[0x15U] = 0x03U; // Sprites 0 and 1 enabled
        vic_regs[0x1CU] = 0x01U; // Sprite 0 Multicolor, Sprite 1 Hi-Res
        vic_regs[0x00U] = 104U;
        vic_regs[0x01U] = 114U;
        vic_regs[0x02U] = 104U;
        vic_regs[0x03U] = 114U;
        (*ram)[0x07F8U] = 0x80U; // $2000
        (*ram)[0x07F9U] = 0x81U; // $2040
        (*ram)[0x2000U] = 0xFFU;
        (*ram)[0x2040U] = 0xAAU;

        vchar64::vice::ViceRipConfig cfg;
        cfg.screenRamAddress = 0x0400U;
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
        cfg.placeActiveSpritesAsEntities = true;
        cfg.autoPairSpriteOverlays = true;

        std::vector<vchar64::EntityType> paired_types;
        vchar64::MapEntityLayer paired_layer;
        const vchar64::SpriteBank paired_bank = vchar64::vice::RipSpritesFromViceSnapshot(
            ram->data(), vic_regs.data(), cfg, &paired_types, &paired_layer);
        QCOMPARE(paired_bank.sprites.size(), static_cast<size_t>(2U));
        QCOMPARE(paired_bank.sprites[0].overlaySpriteIndex, static_cast<int16_t>(1));
        QCOMPARE(paired_types.size(), static_cast<size_t>(1U));
        QCOMPARE(paired_layer.entities.size(), static_cast<size_t>(1U));

        cfg.autoPairSpriteOverlays = false;
        std::vector<vchar64::EntityType> unpaired_types;
        vchar64::MapEntityLayer unpaired_layer;
        const vchar64::SpriteBank unpaired_bank = vchar64::vice::RipSpritesFromViceSnapshot(
            ram->data(), vic_regs.data(), cfg, &unpaired_types, &unpaired_layer);
        QCOMPARE(unpaired_bank.sprites.size(), static_cast<size_t>(2U));
        QCOMPARE(unpaired_bank.sprites[0].overlaySpriteIndex, static_cast<int16_t>(-1));
        QCOMPARE(unpaired_types.size(), static_cast<size_t>(2U));
        QCOMPARE(unpaired_layer.entities.size(), static_cast<size_t>(2U));
    }

    // 3a. ViceSpriteMeta in kActiveVicSprites mode (hw 0, 2, 5 with X-MSB, expandX, expandY, empty sprite 5).
    {
        ram->fill(0U);
        vic_regs.fill(0U);
        vic_regs[0x15U] = static_cast<uint8_t>((1U << 0U) | (1U << 2U) | (1U << 5U));
        vic_regs[0x10U] = static_cast<uint8_t>(1U << 2U); // Sprite 2 X MSB (+256)
        vic_regs[0x1DU] = static_cast<uint8_t>(1U << 0U); // Sprite 0 expandX
        vic_regs[0x17U] = static_cast<uint8_t>(1U << 2U); // Sprite 2 expandY

        vic_regs[0x00U] = 60U;
        vic_regs[0x01U] = 90U;
        vic_regs[0x04U] = 24U; // 256 + 24 = 280
        vic_regs[0x05U] = 120U;
        vic_regs[0x0AU] = 150U;
        vic_regs[0x0BU] = 180U;

        (*ram)[0x07F8U + 0U] = 0x80U; // $2000
        (*ram)[0x07F8U + 2U] = 0x82U; // $2080
        (*ram)[0x07F8U + 5U] = 0x85U; // $2140 (kept all zero -> isEmpty = true)
        (*ram)[0x2000U + 10U] = 0x55U;
        (*ram)[0x2080U + 62U] = 0x01U;

        vchar64::vice::ViceRipConfig cfg;
        cfg.screenRamAddress = 0x0400U;
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;

        std::vector<vchar64::vice::ViceSpriteMeta> meta;
        const vchar64::SpriteBank bank = vchar64::vice::RipSpritesFromViceSnapshot(
            ram->data(), vic_regs.data(), cfg, nullptr, nullptr, &meta);
        QCOMPARE(bank.sprites.size(), static_cast<size_t>(3U));
        QCOMPARE(meta.size(), static_cast<size_t>(3U));

        QCOMPARE(meta[0].ramAddress, static_cast<uint16_t>(0x2000U));
        QCOMPARE(meta[0].hwIndex, 0);
        QCOMPARE(meta[0].vicX, 60);
        QCOMPARE(meta[0].vicY, 90);
        QCOMPARE(meta[0].expandX, true);
        QCOMPARE(meta[0].expandY, false);
        QCOMPARE(meta[0].isEmpty, false);

        QCOMPARE(meta[1].ramAddress, static_cast<uint16_t>(0x2080U));
        QCOMPARE(meta[1].hwIndex, 2);
        QCOMPARE(meta[1].vicX, 280);
        QCOMPARE(meta[1].vicY, 120);
        QCOMPARE(meta[1].expandX, false);
        QCOMPARE(meta[1].expandY, true);
        QCOMPARE(meta[1].isEmpty, false);

        QCOMPARE(meta[2].ramAddress, static_cast<uint16_t>(0x2140U));
        QCOMPARE(meta[2].hwIndex, 5);
        QCOMPARE(meta[2].vicX, 150);
        QCOMPARE(meta[2].vicY, 180);
        QCOMPARE(meta[2].expandX, false);
        QCOMPARE(meta[2].expandY, false);
        QCOMPARE(meta[2].isEmpty, true);
    }

    // 3b. ViceSpriteMeta in kRamBank mode with 16-bit address wraparound ($FFC0, $0000, $0040).
    {
        ram->fill(0U);
        vic_regs.fill(0U);
        (*ram)[0xFFC0U] = 0x80U; // Block 0 non-empty
        // Block 1 ($0000..$003E) left all zero -> isEmpty = true
        (*ram)[0x0040U + 62U] = 0x04U; // Block 2 non-empty

        vchar64::vice::ViceRipConfig cfg;
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
        cfg.spriteBankAddress = 0xFFC0U;
        cfg.spriteCount = 3;

        std::vector<vchar64::vice::ViceSpriteMeta> meta;
        const vchar64::SpriteBank bank = vchar64::vice::RipSpritesFromViceSnapshot(
            ram->data(), vic_regs.data(), cfg, nullptr, nullptr, &meta);
        QCOMPARE(bank.sprites.size(), static_cast<size_t>(3U));
        QCOMPARE(meta.size(), static_cast<size_t>(3U));

        QCOMPARE(meta[0].ramAddress, static_cast<uint16_t>(0xFFC0U));
        QCOMPARE(meta[1].ramAddress, static_cast<uint16_t>(0x0000U));
        QCOMPARE(meta[2].ramAddress, static_cast<uint16_t>(0x0040U));
        for (const vchar64::vice::ViceSpriteMeta& entry : meta) {
            QCOMPARE(entry.hwIndex, -1);
            QCOMPARE(entry.vicX, 0);
            QCOMPARE(entry.vicY, 0);
            QCOMPARE(entry.expandX, false);
            QCOMPARE(entry.expandY, false);
        }
        QCOMPARE(meta[0].isEmpty, false);
        QCOMPARE(meta[1].isEmpty, true);
        QCOMPARE(meta[2].isEmpty, false);
    }
}

void TestViceStudio::testViceSnapshotRipperModes()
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

    vchar64::vice::ViceRipConfig odd_cfg;
    odd_cfg.charsetOrBitmapAddress = odd_charset;
    odd_cfg.screenRamAddress = odd_screen;
    odd_cfg.colorRamAddress = static_cast<int32_t>(odd_color);
    odd_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    odd_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);

    State st1;
    const auto r1 = vchar64::vice::RipFromViceSnapshot(st1, ram.data(), color_ram.data(), vic_regs.data(), odd_cfg);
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

    vchar64::vice::ViceRipConfig tile_cfg;
    tile_cfg.charsetOrBitmapAddress = odd_charset;
    tile_cfg.screenRamAddress = odd_screen;
    tile_cfg.useTileTable = true;
    tile_cfg.tileTableAddress = tile_tbl;
    tile_cfg.tileSize = QSize(2, 2);
    tile_cfg.tileCount = 16;
    tile_cfg.mapSize = QSize(20, 12);

    State st2;
    const auto r2 = vchar64::vice::RipFromViceSnapshot(st2, ram.data(), color_ram.data(), vic_regs.data(), tile_cfg);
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

    vchar64::vice::ViceRipConfig pic_cfg;
    pic_cfg.charsetOrBitmapAddress = bmp_addr;
    pic_cfg.screenRamAddress = scr_addr;
    pic_cfg.colorRamAddress = -1; // Hardware $D800
    pic_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    pic_cfg.pictureRipMode = true;

    State st3;
    const auto r3 = vchar64::vice::RipFromViceSnapshot(st3, ram.data(), color_ram.data(), vic_regs.data(), pic_cfg);
    QVERIFY2(r3.isOk(), qPrintable(r3.errorMessage()));
    QCOMPARE(st3.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QCOMPARE(st3.activeCharCount(), 1000);
    QCOMPARE(st3.charset()[0], uint8_t { 0x5AU });
    QCOMPARE(st3.getScreenColorFromMap(QPoint(0, 0)), 0x3A);
    QCOMPARE(st3.getColorFromMap(QPoint(0, 0)), 0x05);

    // 4. Active VIC-II Sprite Ripping + overlay auto-pairing + entity placement.
    vic_regs[0x15] = 0x07U; // Enable sprites 0, 1, 2
    vic_regs[0x1C] = 0x01U; // Sprite 0 = Multicolor; sprites 1 & 2 = Hi-Res
    vic_regs[0x25] = 0x0AU; // MC0 = light red
    vic_regs[0x26] = 0x09U; // MC1 = brown
    vic_regs[0x27] = 0x05U; // Sprite 0 = green
    vic_regs[0x28] = 0x01U; // Sprite 1 = white (overlay for sprite 0)
    vic_regs[0x29] = 0x07U; // Sprite 2 = yellow
    vic_regs[0x00] = 104U;
    vic_regs[0x01] = 114U;
    vic_regs[0x02] = 104U;
    vic_regs[0x03] = 114U;
    vic_regs[0x04] = 24U; // 256 + 24 = 280
    vic_regs[0x05] = 90U;
    vic_regs[0x10] = 0x04U; // X MSB bit 2 for sprite 2
    ram[scr_addr + 0x03F8U] = 0x80U; // $6000
    ram[scr_addr + 0x03F9U] = 0x81U; // $6040
    ram[scr_addr + 0x03FAU] = 0x82U; // $6080
    ram[0x6000U + 0U] = 0xF0U;
    ram[0x6040U + 1U] = 0x3CU;
    ram[0x6080U + 2U] = 0x81U;

    vchar64::vice::ViceRipConfig active_spr_cfg = pic_cfg;
    active_spr_cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
    active_spr_cfg.placeActiveSpritesAsEntities = true;

    State st4;
    const auto r4 = vchar64::vice::RipFromViceSnapshot(st4, ram.data(), color_ram.data(), vic_regs.data(), active_spr_cfg);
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
    QCOMPARE(st4.entityTypes().size(), size_t { 2U });
    QCOMPARE(st4.entityLayer().entities.size(), size_t { 2U });
    QCOMPARE(st4.entityTypes()[0].spriteIndex, int16_t { 0 });
    QCOMPARE(st4.entityTypes()[1].spriteIndex, int16_t { 2 });
    QCOMPARE(st4.entityLayer().entities[0].x, uint16_t { 11U });
    QCOMPARE(st4.entityLayer().entities[0].y, uint16_t { 9U });
    QCOMPARE(st4.entityLayer().entities[1].x, uint16_t { 33U });
    QCOMPARE(st4.entityLayer().entities[1].y, uint16_t { 6U });

    // 5. Contiguous RAM Bank Sprite Ripping ($6000, 4 sprites, Multicolor).
    vchar64::vice::ViceRipConfig bank_spr_cfg = odd_cfg;
    bank_spr_cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
    bank_spr_cfg.spriteBankAddress = 0x6000U;
    bank_spr_cfg.spriteCount = 4;
    bank_spr_cfg.spriteBankMulticolor = true;

    State st5;
    const auto r5 = vchar64::vice::RipFromViceSnapshot(st5, ram.data(), color_ram.data(), vic_regs.data(), bank_spr_cfg);
    QVERIFY2(r5.isOk(), qPrintable(r5.errorMessage()));
    QCOMPARE(st5.spriteBank().sprites.size(), size_t { 4U });
    QVERIFY(st5.spriteBank().sprites[0].multicolor);
    QCOMPARE(st5.spriteBank().sprites[0].pixels[0], uint8_t { 0xF0U });
    QCOMPARE(st5.spriteBank().sprites[1].pixels[1], uint8_t { 0x3CU });
    QCOMPARE(st5.spriteBank().sprites[2].pixels[2], uint8_t { 0x81U });
    QVERIFY(st5.entityLayer().entities.empty());
}

void TestViceStudio::testViceMergeFilterAndSpriteBankOperations()
{
    vchar64::SpriteBank source_bank;
    source_bank.multicolor0 = 10U;
    source_bank.multicolor1 = 9U;
    for (int i = 0; i < 4; ++i) {
        vchar64::HardwareSprite sprite;
        sprite.name = QStringLiteral("Src%1").arg(i);
        sprite.color = static_cast<uint8_t>((static_cast<unsigned int>(i) + 1U) & 0x0FU);
        sprite.pixels[0] = static_cast<uint8_t>(0x10U + static_cast<unsigned int>(i));
        source_bank.sprites.push_back(sprite);
    }
    source_bank.sprites[0].overlaySpriteIndex = 1;
    source_bank.sprites[2].overlaySpriteIndex = 2; // self-link
    source_bank.sprites[3].overlaySpriteIndex = 99; // out-of-bounds

    std::vector<vchar64::vice::ViceSpriteMeta> source_meta;
    for (int i = 0; i < 4; ++i) {
        vchar64::vice::ViceSpriteMeta meta;
        meta.ramAddress = static_cast<uint16_t>(0x2000U + static_cast<uint16_t>(i * 64));
        meta.hwIndex = i;
        meta.vicX = 100 + i * 24;
        meta.vicY = 90 + i * 10;
        meta.isEmpty = false;
        source_meta.push_back(meta);
    }

    std::vector<vchar64::EntityType> source_types;
    const std::array<int16_t, 3> source_sprite_links { 0, 2, 3 };
    for (size_t i = 0U; i < source_sprite_links.size(); ++i) {
        vchar64::EntityType entity_type;
        entity_type.typeId = static_cast<uint8_t>(i);
        entity_type.name = QStringLiteral("Type%1").arg(i);
        entity_type.spriteIndex = source_sprite_links[i];
        source_types.push_back(entity_type);
    }

    vchar64::MapEntityLayer source_layer;
    source_layer.entities.push_back(vchar64::MapEntity { 2U, 3U, 0U, { 0U, 0U, 0U, 0U } });
    source_layer.entities.push_back(vchar64::MapEntity { 4U, 5U, 1U, { 0U, 0U, 0U, 0U } });
    source_layer.entities.push_back(vchar64::MapEntity { 6U, 7U, 2U, { 0U, 0U, 0U, 0U } });
    source_layer.zones.push_back(vchar64::MapTriggerZone { 1U, 1U, 4U, 4U, 1U, QStringLiteral("Zone0") });

    // Case A: Keep {0, 1, 3}.
    std::vector<vchar64::vice::ViceSpriteMeta> out_meta;
    std::vector<vchar64::EntityType> out_types;
    vchar64::MapEntityLayer out_layer;
    const vchar64::SpriteBank kept_013 = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { true, true, false, true },
        &source_meta,
        &source_types,
        &source_layer,
        &out_meta,
        &out_types,
        &out_layer);
    QCOMPARE(kept_013.sprites.size(), size_t { 3U });
    QCOMPARE(kept_013.multicolor0, uint8_t { 10U });
    QCOMPARE(kept_013.multicolor1, uint8_t { 9U });
    QCOMPARE(kept_013.sprites[0].overlaySpriteIndex, int16_t { 1 });
    QCOMPARE(kept_013.sprites[2].overlaySpriteIndex, int16_t { -1 });
    QCOMPARE(out_meta.size(), size_t { 3U });
    QCOMPARE(out_meta[0].ramAddress, source_meta[0].ramAddress);
    QCOMPARE(out_meta[1].ramAddress, source_meta[1].ramAddress);
    QCOMPARE(out_meta[2].ramAddress, source_meta[3].ramAddress);
    QCOMPARE(out_types.size(), size_t { 2U });
    QCOMPARE(out_types[0].spriteIndex, int16_t { 0 });
    QCOMPARE(out_types[1].spriteIndex, int16_t { 2 });
    QCOMPARE(out_layer.entities.size(), size_t { 2U });
    QCOMPARE(out_layer.entities[0].typeId, uint8_t { 0U });
    QCOMPARE(out_layer.entities[1].typeId, uint8_t { 2U });

    // Self-link sanitization when sprite 2 is kept.
    const vchar64::SpriteBank kept_2 = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { false, false, true, false });
    QCOMPARE(kept_2.sprites.size(), size_t { 1U });
    QCOMPARE(kept_2.sprites[0].overlaySpriteIndex, int16_t { -1 });

    // Case B: Keep {0, 3} (overlay partner 1 excluded -> overlay reset to -1).
    const vchar64::SpriteBank kept_03 = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { true, false, false, true });
    QCOMPARE(kept_03.sprites.size(), size_t { 2U });
    QCOMPARE(kept_03.sprites[0].overlaySpriteIndex, int16_t { -1 });

    // Case C: Empty mask, all-false mask, short mask (size 2), and oversized mask (size 10).
    const vchar64::SpriteBank empty_mask_bank = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { },
        &source_meta,
        &source_types,
        &source_layer,
        &out_meta,
        &out_types,
        &out_layer);
    QVERIFY(empty_mask_bank.sprites.empty());
    QVERIFY(out_meta.empty());
    QVERIFY(out_types.empty());
    QVERIFY(out_layer.isEmpty());

    const vchar64::SpriteBank all_false_bank = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { false, false, false, false },
        &source_meta,
        &source_types,
        &source_layer,
        &out_meta,
        &out_types,
        &out_layer);
    QVERIFY(all_false_bank.sprites.empty());
    QVERIFY(out_meta.empty());
    QVERIFY(out_types.empty());
    QVERIFY(out_layer.isEmpty());

    const vchar64::SpriteBank short_mask_bank = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool> { true, false },
        &source_meta,
        &source_types,
        &source_layer,
        &out_meta,
        &out_types,
        &out_layer);
    QCOMPARE(short_mask_bank.sprites.size(), size_t { 1U });
    QCOMPARE(short_mask_bank.sprites[0].name, QStringLiteral("Src0"));
    QCOMPARE(short_mask_bank.sprites[0].overlaySpriteIndex, int16_t { -1 });
    QCOMPARE(out_meta.size(), size_t { 1U });
    QCOMPARE(out_types.size(), size_t { 1U });
    QCOMPARE(out_layer.entities.size(), size_t { 1U });

    const vchar64::SpriteBank oversized_mask_bank = vchar64::FilterSelectedSprites(
        source_bank,
        std::vector<bool>(10U, true),
        &source_meta,
        &source_types,
        &source_layer,
        &out_meta,
        &out_types,
        &out_layer);
    QCOMPARE(oversized_mask_bank.sprites.size(), size_t { 4U });
    QCOMPARE(out_meta.size(), size_t { 4U });
    QCOMPARE(out_types.size(), size_t { 3U });
    QCOMPARE(out_layer.entities.size(), size_t { 3U });

    // 2. MergeSpriteBanks: Append, Replace, shared colors, animation handling, and 256-sprite cap.
    vchar64::SpriteBank existing_bank;
    existing_bank.multicolor0 = 3U;
    existing_bank.multicolor1 = 4U;
    for (int i = 0; i < 4; ++i) {
        vchar64::HardwareSprite sprite;
        sprite.name = QStringLiteral("Exist%1").arg(i);
        existing_bank.sprites.push_back(sprite);
    }
    existing_bank.animations.push_back(
        vchar64::SpriteAnimation { QStringLiteral("Idle"), { 0U, 2U }, 6U, false });

    vchar64::SpriteBank incoming_bank;
    incoming_bank.multicolor0 = 14U;
    incoming_bank.multicolor1 = 7U;
    for (int i = 0; i < 3; ++i) {
        vchar64::HardwareSprite sprite;
        sprite.name = QStringLiteral("Inc%1").arg(i);
        incoming_bank.sprites.push_back(sprite);
    }
    incoming_bank.sprites[0].overlaySpriteIndex = 1;

    size_t base_offset = 999U;
    size_t appended_count = 999U;
    const vchar64::SpriteBank appended_keep_colors = vchar64::MergeSpriteBanks(
        existing_bank,
        incoming_bank,
        vchar64::ViceSpriteMergeMode::kAppend,
        false,
        &base_offset,
        &appended_count);
    QCOMPARE(base_offset, size_t { 4U });
    QCOMPARE(appended_count, size_t { 3U });
    QCOMPARE(appended_keep_colors.sprites.size(), size_t { 7U });
    QCOMPARE(appended_keep_colors.sprites[4].overlaySpriteIndex, int16_t { 5 });
    QCOMPARE(appended_keep_colors.animations, existing_bank.animations);
    QCOMPARE(appended_keep_colors.multicolor0, existing_bank.multicolor0);
    QCOMPARE(appended_keep_colors.multicolor1, existing_bank.multicolor1);

    const vchar64::SpriteBank appended_update_colors = vchar64::MergeSpriteBanks(
        existing_bank,
        incoming_bank,
        vchar64::ViceSpriteMergeMode::kAppend,
        true);
    QCOMPARE(appended_update_colors.multicolor0, incoming_bank.multicolor0);
    QCOMPARE(appended_update_colors.multicolor1, incoming_bank.multicolor1);
    QCOMPARE(appended_update_colors.animations, existing_bank.animations);

    vchar64::SpriteBank empty_existing;
    empty_existing.multicolor0 = 1U;
    empty_existing.multicolor1 = 2U;
    const vchar64::SpriteBank appended_empty = vchar64::MergeSpriteBanks(
        empty_existing,
        incoming_bank,
        vchar64::ViceSpriteMergeMode::kAppend,
        false,
        &base_offset,
        &appended_count);
    QCOMPARE(base_offset, size_t { 0U });
    QCOMPARE(appended_count, size_t { 3U });
    QCOMPARE(appended_empty.multicolor0, incoming_bank.multicolor0);
    QCOMPARE(appended_empty.multicolor1, incoming_bank.multicolor1);

    const vchar64::SpriteBank replaced_bank = vchar64::MergeSpriteBanks(
        existing_bank,
        incoming_bank,
        vchar64::ViceSpriteMergeMode::kReplace,
        false,
        &base_offset,
        &appended_count);
    QCOMPARE(base_offset, size_t { 0U });
    QCOMPARE(appended_count, size_t { 3U });
    QCOMPARE(replaced_bank.sprites.size(), size_t { 3U });
    QVERIFY(replaced_bank.animations.empty());
    QCOMPARE(replaced_bank.multicolor0, incoming_bank.multicolor0);
    QCOMPARE(replaced_bank.multicolor1, incoming_bank.multicolor1);

    vchar64::SpriteBank near_full_bank;
    near_full_bank.sprites.resize(254U);
    vchar64::SpriteBank four_incoming;
    four_incoming.sprites.resize(4U);
    four_incoming.sprites[0].overlaySpriteIndex = 1; // survives -> 255
    four_incoming.sprites[1].overlaySpriteIndex = 2; // truncated target -> -1
    const vchar64::SpriteBank capped_append = vchar64::MergeSpriteBanks(
        near_full_bank,
        four_incoming,
        vchar64::ViceSpriteMergeMode::kAppend,
        false,
        &base_offset,
        &appended_count);
    QCOMPARE(capped_append.sprites.size(), vchar64::SpriteBank::kMaxSprites);
    QCOMPARE(base_offset, size_t { 254U });
    QCOMPARE(appended_count, size_t { 2U });
    QCOMPARE(capped_append.sprites[254].overlaySpriteIndex, int16_t { 255 });
    QCOMPARE(capped_append.sprites[255].overlaySpriteIndex, int16_t { -1 });

    four_incoming.sprites[1].overlaySpriteIndex = 1;
    const vchar64::SpriteBank capped_self_link = vchar64::MergeSpriteBanks(
        near_full_bank,
        four_incoming,
        vchar64::ViceSpriteMergeMode::kAppend,
        false);
    QCOMPARE(capped_self_link.sprites[255].overlaySpriteIndex, int16_t { -1 });

    vchar64::SpriteBank oversized_incoming;
    oversized_incoming.sprites.resize(260U);
    oversized_incoming.sprites[0].overlaySpriteIndex = 257;
    oversized_incoming.sprites[1].overlaySpriteIndex = 1;
    oversized_incoming.sprites[2].overlaySpriteIndex = 3;
    const vchar64::SpriteBank capped_replace = vchar64::MergeSpriteBanks(
        existing_bank,
        oversized_incoming,
        vchar64::ViceSpriteMergeMode::kReplace,
        false,
        &base_offset,
        &appended_count);
    QCOMPARE(base_offset, size_t { 0U });
    QCOMPARE(appended_count, vchar64::SpriteBank::kMaxSprites);
    QCOMPARE(capped_replace.sprites.size(), vchar64::SpriteBank::kMaxSprites);
    QCOMPARE(capped_replace.sprites[0].overlaySpriteIndex, int16_t { -1 });
    QCOMPARE(capped_replace.sprites[1].overlaySpriteIndex, int16_t { -1 });
    QCOMPARE(capped_replace.sprites[2].overlaySpriteIndex, int16_t { 3 });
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
    State text_2x2_arb;
    init_arbitrary_state(text_2x2_arb, QSize(2, 2), 32);
    State bitmap_hr;
    init_bitmap_state(bitmap_hr, State::CHARACTER_MODE_BITMAP_HIRES);
    State bitmap_mc;
    init_bitmap_state(bitmap_mc, State::CHARACTER_MODE_BITMAP_MULTICOLOR);

    vchar64::ViceMergePayload payload_text_1x1;
    payload_text_1x1.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };

    vchar64::ViceMergePayload payload_bitmap;
    payload_bitmap.isBitmapSource = true;

    vchar64::ViceMergePayload payload_2x2_arb;
    payload_2x2_arb.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 32 };

    vchar64::ViceMergePayload payload_4x4_arb;
    payload_4x4_arb.tileProperties = State::TileProperties { QSize(4, 4), 1, State::TILE_LAYOUT_ARBITRARY, 16 };

    auto verify_case = [](const State& target,
                           const vchar64::ViceMergePayload& payload,
                           bool expect_charset,
                           bool expect_map,
                           bool expect_vic_colors,
                           bool expect_bg_only) {
        const vchar64::ViceMergeCompatibility compat = vchar64::CheckViceMergeCompatibility(target, payload);
        QCOMPARE(compat.canMergeCharset, expect_charset);
        QCOMPARE(compat.canMergeMap, expect_map);
        QCOMPARE(compat.canMergeVicColors, expect_vic_colors);
        QCOMPARE(compat.vicColorsBgOnly, expect_bg_only);
        if (!expect_charset || !expect_map || !expect_vic_colors) {
            QVERIFY(!compat.incompatibilityReason.isEmpty());
        } else {
            QVERIFY(compat.incompatibilityReason.isEmpty());
        }
    };

    verify_case(text_1x1_formula, payload_text_1x1, true, true, true, false);
    verify_case(text_1x1_formula, payload_bitmap, false, false, true, false);
    verify_case(bitmap_hr, payload_text_1x1, false, false, false, false);
    verify_case(bitmap_mc, payload_text_1x1, false, false, true, true);
    verify_case(text_2x2_arb, payload_2x2_arb, true, true, true, false);
    verify_case(text_2x2_formula, payload_2x2_arb, true, false, true, false);
    verify_case(text_1x1_formula, payload_2x2_arb, true, false, true, false);
    verify_case(text_2x2_arb, payload_text_1x1, true, false, true, false);
    verify_case(text_2x2_arb, payload_4x4_arb, true, false, true, false);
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

        vchar64::ViceMergeSelection empty_sel;
        const vchar64::Result<vchar64::ImportReport> r_empty = vchar64::ApplyViceMergeToState(target, payload, empty_sel);
        QVERIFY(!r_empty.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        vchar64::ViceMergeSelection ent_only_sel;
        ent_only_sel.importEntities = true;
        ent_only_sel.importSprites = false;
        const vchar64::Result<vchar64::ImportReport> r_ent_only = vchar64::ApplyViceMergeToState(target, payload, ent_only_sel);
        QVERIFY(!r_ent_only.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bmp_payload = payload;
        bmp_payload.isBitmapSource = true;
        vchar64::ViceMergeSelection charset_sel;
        charset_sel.importCharset = true;
        const vchar64::Result<vchar64::ImportReport> r_bmp_src = vchar64::ApplyViceMergeToState(target, bmp_payload, charset_sel);
        QVERIFY(!r_bmp_src.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        State bmp_hires_target;
        QVERIFY(bmp_hires_target.assignImportedBuffers(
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
        bmp_hires_target.clearUndoStack();
        const vchar64::Result<vchar64::ImportReport> r_bmp_tgt_cs = vchar64::ApplyViceMergeToState(bmp_hires_target, payload, charset_sel);
        QVERIFY(!r_bmp_tgt_cs.isOk());
        QCOMPARE(bmp_hires_target.undoStack()->count(), 0);

        vchar64::ViceMergeSelection vic_colors_sel;
        vic_colors_sel.importVicColors = true;
        const vchar64::Result<vchar64::ImportReport> r_bmp_hr_vic = vchar64::ApplyViceMergeToState(bmp_hires_target, payload, vic_colors_sel);
        QVERIFY(!r_bmp_hr_vic.isOk());
        QCOMPARE(bmp_hires_target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bad_charset_payload = payload;
        bad_charset_payload.charset.assign(1024U, 0xAAU);
        const vchar64::Result<vchar64::ImportReport> r_bad_cs = vchar64::ApplyViceMergeToState(target, bad_charset_payload, charset_sel);
        QVERIFY(!r_bad_cs.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        vchar64::ViceMergePayload bad_map_payload = payload;
        bad_map_payload.mapCells.assign(100U, 0U);
        vchar64::ViceMergeSelection map_add_sel;
        map_add_sel.importMap = true;
        map_add_sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        const vchar64::Result<vchar64::ImportReport> r_bad_map = vchar64::ApplyViceMergeToState(target, bad_map_payload, map_add_sel);
        QVERIFY(!r_bad_map.isOk());
        QCOMPARE(target.undoStack()->count(), 0);

        State formula_2x2;
        QVERIFY(formula_2x2.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        formula_2x2.clearUndoStack();
        vchar64::ViceMergePayload arb_2x2_payload = payload;
        arb_2x2_payload.tileProperties = State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 32 };
        const vchar64::Result<vchar64::ImportReport> r_formula = vchar64::ApplyViceMergeToState(formula_2x2, arb_2x2_payload, map_add_sel);
        QVERIFY(!r_formula.isOk());
        QCOMPARE(formula_2x2.undoStack()->count(), 0);

        State full_maps_state;
        std::vector<State::MapBuffer> maps_255(static_cast<size_t>(State::kMaxMaps), State::MapBuffer(1U, 0U));
        std::vector<State::ColorMapBuffer> colors_255(static_cast<size_t>(State::kMaxMaps), State::ColorMapBuffer(1U, 0x0BU));
        QVERIFY(full_maps_state.replaceMaps(QSize(1, 1), std::move(maps_255), std::move(colors_255)));
        full_maps_state.clearUndoStack();
        const vchar64::Result<vchar64::ImportReport> r_max_maps = vchar64::ApplyViceMergeToState(full_maps_state, payload, map_add_sel);
        QVERIFY(!r_max_maps.isOk());
        QCOMPARE(full_maps_state.undoStack()->count(), 0);
    }

    // 1h. kReplaceActiveMap exceeding kMaxTotalMapCells.
    {
        State near_cap_state;
        const size_t full_4096_cells = 4096U * 4096U;
        const size_t almost_4096_cells = 4096U * 4095U;
        std::vector<QSize> var_sizes {
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4096),
            QSize(4096, 4095),
            QSize(40, 25),
        };
        std::vector<State::MapBuffer> var_maps;
        var_maps.reserve(5U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(full_4096_cells, 0U);
        var_maps.emplace_back(almost_4096_cells, 0U);
        var_maps.emplace_back(1000U, 0U);
        QVERIFY(near_cap_state.assignImportedBuffersVariableMaps(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(256),
            std::move(var_sizes),
            std::move(var_maps),
            std::vector<State::ColorMapBuffer> { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            std::vector<uint16_t> { },
            State::CHARACTER_MODE_HIRES));
        near_cap_state.setMapIndex(4);
        near_cap_state.clearUndoStack();

        vchar64::ViceMergePayload too_big_replace;
        too_big_replace.mapSize = QSize(100, 50);
        too_big_replace.mapCells.assign(5000U, 0U);
        vchar64::ViceMergeSelection replace_sel;
        replace_sel.importMap = true;
        replace_sel.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;
        const vchar64::Result<vchar64::ImportReport> r_cap = vchar64::ApplyViceMergeToState(near_cap_state, too_big_replace, replace_sel);
        QVERIFY(!r_cap.isOk());
        QCOMPARE(near_cap_state.undoStack()->count(), 0);
        QCOMPARE(near_cap_state.getMapSize(4), QSize(40, 25));
    }

    // 2. Scenario A: Incremental Sprites (Append) + Entities + gap-filling typeId + single undo/redo.
    {
        State target;
        QVERIFY(target.replaceMap(
            QSize(40, 200),
            State::MapBuffer(8000U, 5U),
            State::ColorMapBuffer(8000U, 0x0DU)));
        target.setCharMaterialDirect(10, 3U);

        vchar64::SpriteBank initial_bank;
        initial_bank.multicolor0 = 2U;
        initial_bank.multicolor1 = 8U;
        for (int i = 0; i < 4; ++i) {
            vchar64::HardwareSprite sprite;
            sprite.name = QStringLiteral("Base%1").arg(i);
            sprite.pixels[0] = static_cast<uint8_t>(i + 1);
            initial_bank.sprites.push_back(sprite);
        }
        initial_bank.animations.push_back(
            vchar64::SpriteAnimation { QStringLiteral("Walk"), { 0U, 1U }, 5U, false });
        target.setSpriteBankDirect(initial_bank);

        std::vector<vchar64::EntityType> initial_types;
        vchar64::EntityType existing_type_0;
        existing_type_0.typeId = 0U;
        existing_type_0.name = QStringLiteral("Player");
        existing_type_0.spriteIndex = 0;
        vchar64::EntityType existing_type_2;
        existing_type_2.typeId = 2U;
        existing_type_2.name = QStringLiteral("Boss");
        existing_type_2.spriteIndex = 2;
        initial_types.push_back(existing_type_0);
        initial_types.push_back(existing_type_2);

        vchar64::MapEntityLayer initial_layer;
        initial_layer.entities.push_back(vchar64::MapEntity { 3U, 4U, 0U, { 1U, 0U, 0U, 0U } });
        initial_layer.zones.push_back(vchar64::MapTriggerZone { 0U, 0U, 10U, 10U, 7U, QStringLiteral("Start") });
        target.setEntityDataDirect(initial_types, std::vector<vchar64::MapEntityLayer> { initial_layer });
        target.clearUndoStack();

        const State::MapBuffer map_before = target.map();

        vchar64::ViceMergePayload payload;
        payload.sprites.multicolor0 = 15U;
        payload.sprites.multicolor1 = 14U;
        for (int i = 0; i < 4; ++i) {
            vchar64::HardwareSprite sprite;
            sprite.name = QStringLiteral("Vice%1").arg(i);
            sprite.pixels[1] = static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(i));
            payload.sprites.sprites.push_back(sprite);

            vchar64::vice::ViceSpriteMeta meta;
            meta.hwIndex = i;
            meta.vicX = 104 + i * 16;
            meta.vicY = 114;
            meta.isEmpty = false;
            payload.spriteMeta.push_back(meta);
        }
        payload.sprites.sprites[0].overlaySpriteIndex = 1;

        const std::array<int16_t, 3> incoming_links { 0, 2, 3 };
        for (size_t i = 0U; i < incoming_links.size(); ++i) {
            vchar64::EntityType incoming_type;
            incoming_type.typeId = static_cast<uint8_t>(i);
            incoming_type.name = QStringLiteral("VicEnt%1").arg(i);
            incoming_type.spriteIndex = incoming_links[i];
            payload.entityTypes.push_back(incoming_type);
            payload.entityLayer.entities.push_back(
                vchar64::MapEntity { 1U, 1U, incoming_type.typeId, { 0U, 0U, 0U, 0U } });
        }

        vchar64::ViceMergeSelection selection;
        selection.importSprites = true;
        selection.spriteMode = vchar64::ViceSpriteMergeMode::kAppend;
        selection.updateSharedSpriteColors = false;
        selection.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> result = vchar64::ApplyViceMergeToState(target, payload, selection);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.spriteBank().sprites.size(), size_t { 8U });
        QCOMPARE(target.spriteBank().sprites[4].overlaySpriteIndex, int16_t { 5 });
        QCOMPARE(target.spriteBank().animations, initial_bank.animations);
        QCOMPARE(target.spriteBank().multicolor0, initial_bank.multicolor0);
        QCOMPARE(target.spriteBank().multicolor1, initial_bank.multicolor1);
        QCOMPARE(target.entityTypes().size(), size_t { 5U });
        QCOMPARE(target.entityTypes()[2].typeId, uint8_t { 1U });
        QCOMPARE(target.entityTypes()[2].spriteIndex, int16_t { 4 });
        QCOMPARE(target.entityTypes()[3].typeId, uint8_t { 3U });
        QCOMPARE(target.entityTypes()[3].spriteIndex, int16_t { 6 });
        QCOMPARE(target.entityTypes()[4].typeId, uint8_t { 4U });
        QCOMPARE(target.entityTypes()[4].spriteIndex, int16_t { 7 });
        QCOMPARE(target.entityLayer().entities.size(), size_t { 4U });
        QCOMPARE(target.entityLayer().entities[0], initial_layer.entities[0]);
        QCOMPARE(target.entityLayer().zones, initial_layer.zones);
        QCOMPARE(target.getCharMaterial(10), uint8_t { 3U });
        QCOMPARE(target.map(), map_before);

        const vchar64::SpriteBank merged_bank_snapshot = target.spriteBank();
        const std::vector<vchar64::EntityType> merged_types_snapshot = target.entityTypes();
        const vchar64::MapEntityLayer merged_layer_snapshot = target.entityLayer();

        target.undo();
        QVERIFY(target.undoStack()->isClean());
        QCOMPARE(target.spriteBank(), initial_bank);
        QCOMPARE(target.entityTypes(), initial_types);
        QCOMPARE(target.entityLayer(), initial_layer);

        target.redo();
        QCOMPARE(target.spriteBank(), merged_bank_snapshot);
        QCOMPARE(target.entityTypes(), merged_types_snapshot);
        QCOMPARE(target.entityLayer(), merged_layer_snapshot);
    }

    // 3. Scenario B: Destination tile-size projection, explicit clamping, and empty spriteMeta fallback.
    {
        State target;
        const size_t tile_table_entries = 16U * 2U * 2U;
        QVERIFY(target.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(16),
            QSize(10, 6),
            std::vector<State::MapBuffer> { State::MapBuffer(60U, 0U) },
            std::vector<State::ColorMapBuffer> { State::ColorMapBuffer(60U, 0x0BU) },
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 16 },
            std::vector<uint16_t>(tile_table_entries, 0U),
            State::CHARACTER_MODE_HIRES));
        target.clearUndoStack();

        vchar64::ViceMergePayload meta_payload;
        meta_payload.sprites.sprites.resize(2U);
        vchar64::vice::ViceSpriteMeta meta_hi;
        meta_hi.hwIndex = 0;
        meta_hi.vicX = 320;
        meta_hi.vicY = 240;
        vchar64::vice::ViceSpriteMeta meta_lo;
        meta_lo.hwIndex = 1;
        meta_lo.vicX = 12;
        meta_lo.vicY = 30;
        meta_payload.spriteMeta = { meta_hi, meta_lo };

        vchar64::EntityType et0;
        et0.typeId = 0U;
        et0.spriteIndex = 0;
        vchar64::EntityType et1;
        et1.typeId = 1U;
        et1.spriteIndex = 1;
        meta_payload.entityTypes = { et0, et1 };
        meta_payload.entityLayer.entities = {
            vchar64::MapEntity { 0U, 0U, 0U, { 0U, 0U, 0U, 0U } },
            vchar64::MapEntity { 5U, 5U, 1U, { 0U, 0U, 0U, 0U } },
        };

        vchar64::ViceMergeSelection sel;
        sel.importSprites = true;
        sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> r_meta = vchar64::ApplyViceMergeToState(target, meta_payload, sel);
        QVERIFY2(r_meta.isOk(), qPrintable(r_meta.errorMessage()));
        QCOMPARE(target.entityLayer().entities.size(), size_t { 2U });
        QCOMPARE(target.entityLayer().entities[0].x, uint16_t { 9U });
        QCOMPARE(target.entityLayer().entities[0].y, uint16_t { 5U });
        QCOMPARE(target.entityLayer().entities[1].x, uint16_t { 0U });
        QCOMPARE(target.entityLayer().entities[1].y, uint16_t { 0U });

        vchar64::ViceMergePayload fallback_payload;
        fallback_payload.sprites.sprites.resize(1U);
        vchar64::EntityType fallback_type;
        fallback_type.typeId = 0U;
        fallback_type.spriteIndex = 0;
        fallback_payload.entityTypes = { fallback_type };
        fallback_payload.entityLayer.entities = {
            vchar64::MapEntity { 99U, 88U, 0U, { 0U, 0U, 0U, 0U } },
        };
        const vchar64::Result<vchar64::ImportReport> r_fb = vchar64::ApplyViceMergeToState(target, fallback_payload, sel);
        QVERIFY2(r_fb.isOk(), qPrintable(r_fb.errorMessage()));
        QCOMPARE(target.entityLayer().entities.size(), size_t { 3U });
        QCOMPARE(target.entityLayer().entities[2].x, uint16_t { 9U });
        QCOMPARE(target.entityLayer().entities[2].y, uint16_t { 5U });
    }

    // 4. Scenario C: 256-sprite cap, 256-typeId cap, and 4096 entity-per-map cap warnings.
    {
        State spr_cap_state;
        vchar64::SpriteBank bank_254;
        bank_254.sprites.resize(254U);
        spr_cap_state.setSpriteBankDirect(bank_254);
        spr_cap_state.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.sprites.sprites.resize(4U);
        const std::array<int16_t, 3> links { 0, 2, 3 };
        for (size_t i = 0U; i < links.size(); ++i) {
            vchar64::EntityType et;
            et.typeId = static_cast<uint8_t>(i);
            et.spriteIndex = links[i];
            payload.entityTypes.push_back(et);
            payload.entityLayer.entities.push_back(
                vchar64::MapEntity { static_cast<uint16_t>(i), 0U, et.typeId, { 0U, 0U, 0U, 0U } });
        }

        vchar64::ViceMergeSelection sel;
        sel.importSprites = true;
        sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> r_spr_cap = vchar64::ApplyViceMergeToState(spr_cap_state, payload, sel);
        QVERIFY2(r_spr_cap.isOk(), qPrintable(r_spr_cap.errorMessage()));
        QCOMPARE(spr_cap_state.spriteBank().sprites.size(), vchar64::SpriteBank::kMaxSprites);
        QCOMPARE(spr_cap_state.entityTypes().size(), size_t { 1U });
        QCOMPARE(spr_cap_state.entityTypes()[0].spriteIndex, int16_t { 254 });
        QCOMPARE(spr_cap_state.entityLayer().entities.size(), size_t { 1U });
        QVERIFY(r_spr_cap.value().warnings.size() >= 2);

        State type_cap_state;
        std::vector<vchar64::EntityType> all_256_types;
        all_256_types.reserve(256U);
        for (int id = 0; id < 256; ++id) {
            vchar64::EntityType et;
            et.typeId = static_cast<uint8_t>(id);
            all_256_types.push_back(et);
        }
        type_cap_state.setEntityDataDirect(all_256_types, std::vector<vchar64::MapEntityLayer>(1U));
        type_cap_state.clearUndoStack();

        vchar64::ViceMergePayload one_ent_payload;
        one_ent_payload.sprites.sprites.resize(1U);
        vchar64::EntityType extra_type;
        extra_type.typeId = 0U;
        extra_type.spriteIndex = 0;
        one_ent_payload.entityTypes.push_back(extra_type);
        one_ent_payload.entityLayer.entities.push_back(
            vchar64::MapEntity { 1U, 1U, 0U, { 0U, 0U, 0U, 0U } });
        const vchar64::Result<vchar64::ImportReport> r_type_cap = vchar64::ApplyViceMergeToState(type_cap_state, one_ent_payload, sel);
        QVERIFY2(r_type_cap.isOk(), qPrintable(r_type_cap.errorMessage()));
        QCOMPARE(type_cap_state.entityTypes().size(), size_t { 256U });
        QVERIFY(type_cap_state.entityLayer().entities.empty());
        QVERIFY(!r_type_cap.value().warnings.isEmpty());

        State ent_cap_state;
        vchar64::MapEntityLayer almost_full_layer;
        almost_full_layer.entities.assign(
            vchar64::MapEntityLayer::kMaxEntitiesPerMap - 1U,
            vchar64::MapEntity { 0U, 0U, 0U, { 0U, 0U, 0U, 0U } });
        vchar64::EntityType base_et;
        base_et.typeId = 0U;
        ent_cap_state.setEntityDataDirect(
            std::vector<vchar64::EntityType> { base_et },
            std::vector<vchar64::MapEntityLayer> { almost_full_layer });
        ent_cap_state.clearUndoStack();

        vchar64::ViceMergePayload three_ents_payload;
        three_ents_payload.sprites.sprites.resize(1U);
        vchar64::EntityType inc_et;
        inc_et.typeId = 0U;
        inc_et.spriteIndex = 0;
        three_ents_payload.entityTypes.push_back(inc_et);
        for (int i = 0; i < 3; ++i) {
            three_ents_payload.entityLayer.entities.push_back(
                vchar64::MapEntity { static_cast<uint16_t>(i + 1), 2U, 0U, { 0U, 0U, 0U, 0U } });
        }
        const vchar64::Result<vchar64::ImportReport> r_ent_cap = vchar64::ApplyViceMergeToState(ent_cap_state, three_ents_payload, sel);
        QVERIFY2(r_ent_cap.isOk(), qPrintable(r_ent_cap.errorMessage()));
        QCOMPARE(ent_cap_state.entityLayer().entities.size(), vchar64::MapEntityLayer::kMaxEntitiesPerMap);
        QVERIFY(!r_ent_cap.value().warnings.isEmpty());
    }

    // 5. Scenario D: Charset-only merge preserves metadata & maps, single undo restores original.
    {
        State target;
        target.setCharMaterialDirect(5, 7U);
        target.setTileTagDirect(3, 42U);
        target.setTileNameDirect(3, QStringLiteral("Wall"));
        vchar64::SpriteBank bank;
        bank.sprites.resize(1U);
        bank.sprites[0].name = QStringLiteral("KeepMe");
        target.setSpriteBankDirect(bank);
        target.clearUndoStack();

        const State::CharsetBuffer original_charset = target.charset();
        const State::MapBuffer original_map = target.map();

        vchar64::ViceMergePayload payload;
        payload.charset.assign(State::CHAR_BUFFER_SIZE, 0xA5U);
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;

        const vchar64::Result<vchar64::ImportReport> res = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.charset(), payload.charset);
        QCOMPARE(target.getCharMaterial(5), uint8_t { 7U });
        QCOMPARE(target.getTileTag(3), uint8_t { 42U });
        QCOMPARE(target.getTileName(3), QStringLiteral("Wall"));
        QCOMPARE(target.spriteBank(), bank);
        QCOMPARE(target.map(), original_map);

        target.undo();
        QCOMPARE(target.charset(), original_charset);
    }

    // 6. Scenario E: Map (kAddNewMapTab 40x25) + VIC Colors + Sprites + Entities & command ordering.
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
        payload.sprites.sprites.resize(1U);
        payload.sprites.sprites[0].name = QStringLiteral("Hero");
        vchar64::EntityType ent_type;
        ent_type.typeId = 0U;
        ent_type.name = QStringLiteral("VicHero");
        ent_type.spriteIndex = 0;
        payload.entityTypes.push_back(ent_type);
        payload.entityLayer.entities.push_back(vchar64::MapEntity { 12U, 8U, 0U, { 0U, 0U, 0U, 0U } });

        vchar64::ViceMergeSelection sel;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        sel.newMapName = QStringLiteral("Level 2");
        sel.importVicColors = true;
        sel.importSprites = true;
        sel.spriteMode = vchar64::ViceSpriteMergeMode::kAppend;
        sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> res = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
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

        QVERIFY(target.entityLayer(0).entities.empty());
        QCOMPARE(target.entityLayer(1).entities.size(), size_t { 1U });

        const QImage img_map0 = DocumentImageRenderer::renderMap(target, 0, false);
        const QImage img_map1 = DocumentImageRenderer::renderMap(target, 1, false);
        QCOMPARE(img_map0.size(), QSize(320, 1600));
        QCOMPARE(img_map1.size(), QSize(320, 200));

        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        QCOMPARE(target.getMapIndex(), 0);
        QCOMPARE(target.getMapSize(), QSize(40, 200));
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 0U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 3U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 4U });
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND3), uint8_t { 5U });
        QVERIFY(target.spriteBank().sprites.empty());
        QVERIFY(target.entityTypes().empty());

        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapIndex(), 1);
        QCOMPARE(target.getMapSize(1), QSize(40, 25));
        QCOMPARE(target.getMapName(1), QStringLiteral("Level 2"));
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 6U });
        QCOMPARE(target.spriteBank().sprites.size(), size_t { 1U });
        QCOMPARE(target.entityLayer(1).entities.size(), size_t { 1U });
    }

    // 7. Scenario F: Map (kReplaceActiveMap 40x25) on 40x200 active Map 0 + untouched Map 1 (30x30).
    {
        State target;
        std::vector<QSize> sizes { QSize(40, 200), QSize(30, 30) };
        State::MapBuffer map0_orig(8000U, 3U);
        map0_orig[7999] = 77U;
        State::ColorMapBuffer color0_orig(8000U, 0x09U);
        color0_orig[7999] = 0x0EU;
        std::vector<State::MapBuffer> maps { map0_orig, State::MapBuffer(900U, 4U) };
        std::vector<State::ColorMapBuffer> colors { color0_orig, State::ColorMapBuffer(900U, 0x05U) };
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

        vchar64::ViceMergeSelection sel;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kReplaceActiveMap;

        const vchar64::Result<vchar64::ImportReport> res = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.getMapSize(0), QSize(40, 25));
        QCOMPARE(target.getMapSize(1), QSize(30, 30));
        QCOMPARE(target.getTileIndexFromMap(0, QPoint(0, 0)), 42);
        QCOMPARE(target.colorMapAt(0)[0], uint8_t { 0x0CU });
        QCOMPARE(target.colorMapAt(0)[499], uint8_t { 0x0CU });
        QCOMPARE(target.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);

        target.undo();
        QCOMPARE(target.getMapSize(0), QSize(40, 200));
        QCOMPARE(target.mapAt(0), map0_orig);
        QCOMPARE(target.colorMapAt(0), color0_orig);
        QCOMPARE(target.getMapSize(1), QSize(30, 30));
    }

    // 8. Scenario G: Bitmap Multicolor target merges ONLY $D021 + sprites.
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
        payload.sprites.sprites.resize(2U);
        payload.sprites.sprites[0].name = QStringLiteral("BmpSpr0");

        vchar64::ViceMergeSelection sel;
        sel.importVicColors = true;
        sel.importSprites = true;

        const vchar64::Result<vchar64::ImportReport> res = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(target.undoStack()->count(), 1);
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 6U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR1), uint8_t { 3U });
        QCOMPARE(target.basePenColor(State::PEN_MULTICOLOR2), uint8_t { 4U });
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND3), uint8_t { 5U });
        QCOMPARE(target.getScreenColorFromMap(QPoint(0, 0)), 0x3A);
        QCOMPARE(target.spriteBank().sprites.size(), size_t { 2U });

        target.undo();
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 0U });
        QVERIFY(target.spriteBank().sprites.empty());
    }

    // 9. Scenario H: Full 256-sprite bank no-op, identical charset/VIC no-op, cross-map orphan IDs.
    {
        State full_bank_state;
        vchar64::SpriteBank bank_256;
        bank_256.sprites.resize(vchar64::SpriteBank::kMaxSprites);
        full_bank_state.setSpriteBankDirect(bank_256);
        full_bank_state.clearUndoStack();
        QVERIFY(full_bank_state.undoStack()->isClean());

        vchar64::ViceMergePayload full_payload;
        full_payload.sprites.sprites.resize(4U);
        vchar64::EntityType linked_type;
        linked_type.typeId = 0U;
        linked_type.spriteIndex = 0;
        full_payload.entityTypes.push_back(linked_type);
        full_payload.entityLayer.entities.push_back(
            vchar64::MapEntity { 2U, 3U, 0U, { 0U, 0U, 0U, 0U } });

        vchar64::ViceMergeSelection full_sel;
        full_sel.importSprites = true;
        full_sel.spriteMode = vchar64::ViceSpriteMergeMode::kAppend;
        full_sel.updateSharedSpriteColors = false;
        full_sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> r_full
            = vchar64::ApplyViceMergeToState(full_bank_state, full_payload, full_sel);
        QVERIFY2(r_full.isOk(), qPrintable(r_full.errorMessage()));
        QCOMPARE(full_bank_state.undoStack()->count(), 0);
        QVERIFY(full_bank_state.undoStack()->isClean());
        QCOMPARE(full_bank_state.spriteBank().sprites.size(), vchar64::SpriteBank::kMaxSprites);
        QVERIFY(full_bank_state.entityTypes().empty());
        QVERIFY(full_bank_state.entityLayer().entities.empty());
        QVERIFY(r_full.value().warnings.size() >= 2);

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

        vchar64::ViceMergeSelection cs_only_sel;
        cs_only_sel.importCharset = true;
        const vchar64::Result<vchar64::ImportReport> r_same_cs
            = vchar64::ApplyViceMergeToState(identical_state, identical_payload, cs_only_sel);
        QVERIFY2(r_same_cs.isOk(), qPrintable(r_same_cs.errorMessage()));
        QCOMPARE(identical_state.undoStack()->count(), 0);
        QVERIFY(identical_state.undoStack()->isClean());

        cs_only_sel.importVicColors = true;
        const vchar64::Result<vchar64::ImportReport> r_same_both
            = vchar64::ApplyViceMergeToState(identical_state, identical_payload, cs_only_sel);
        QVERIFY2(r_same_both.isOk(), qPrintable(r_same_both.errorMessage()));
        QCOMPARE(identical_state.undoStack()->count(), 0);
        QVERIFY(identical_state.undoStack()->isClean());

        State orphan_state;
        vchar64::MapEntityLayer map0_orphan_layer;
        map0_orphan_layer.entities.push_back(
            vchar64::MapEntity { 4U, 5U, 0U, { 0U, 0U, 0U, 0U } });
        orphan_state.setEntityDataDirect(
            std::vector<vchar64::EntityType> { },
            std::vector<vchar64::MapEntityLayer> { map0_orphan_layer });
        orphan_state.clearUndoStack();

        vchar64::ViceMergePayload orphan_payload;
        orphan_payload.mapSize = QSize(40, 25);
        orphan_payload.mapCells.assign(1000U, 1U);
        orphan_payload.sprites.sprites.resize(1U);
        vchar64::EntityType new_et;
        new_et.typeId = 0U;
        new_et.name = QStringLiteral("Map1Hero");
        new_et.spriteIndex = 0;
        orphan_payload.entityTypes.push_back(new_et);
        orphan_payload.entityLayer.entities.push_back(
            vchar64::MapEntity { 8U, 9U, 0U, { 0U, 0U, 0U, 0U } });

        vchar64::ViceMergeSelection orphan_sel;
        orphan_sel.importMap = true;
        orphan_sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        orphan_sel.newMapName = QStringLiteral("Map1");
        orphan_sel.importSprites = true;
        orphan_sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> r_orphan
            = vchar64::ApplyViceMergeToState(orphan_state, orphan_payload, orphan_sel);
        QVERIFY2(r_orphan.isOk(), qPrintable(r_orphan.errorMessage()));
        QCOMPARE(orphan_state.getMapCount(), 2);
        QCOMPARE(orphan_state.entityTypes().size(), size_t { 1U });
        QCOMPARE(orphan_state.entityTypes()[0].typeId, uint8_t { 1U });
        QCOMPARE(orphan_state.entityLayer(0).entities.size(), size_t { 1U });
        QCOMPARE(orphan_state.entityLayer(0).entities[0].typeId, uint8_t { 0U });
        QCOMPARE(orphan_state.entityLayer(1).entities.size(), size_t { 1U });
        QCOMPARE(orphan_state.entityLayer(1).entities[0].typeId, uint8_t { 1U });
    }
}

void TestViceStudio::testViceRamboFullAssetRipAndMapScanner()
{
    const QString rambo_path = SourcePath(QStringLiteral("tests/rambo.vsf"));
    QVERIFY2(QFile::exists(rambo_path), qPrintable(rambo_path));

    QFile file(rambo_path);
    std::vector<uint8_t> ram(65536U, 0U);
    std::array<uint8_t, 1024> cram { };
    std::array<uint8_t, 64> vic_regs { };
    uint16_t cs_addr = 0U;
    uint16_t sr_addr = 0U;
    vchar64::vice::ViceSnapshotInfo info;
    const vchar64::Result<vchar64::ImportReport> parsed = vchar64::vice::ParseViceSnapshotToBuffers(
        file,
        ram.data(),
        &cs_addr,
        &sr_addr,
        cram.data(),
        vic_regs.data(),
        &info);
    QVERIFY2(parsed.isOk(), qPrintable(parsed.errorMessage()));

    const int est_h = vchar64::EstimateViceMapHeight(ram.data(), 0xE000U, 16, 67, false);
    QCOMPARE(est_h, 238);

    const std::vector<std::pair<int, int>> excludes {
        { 0xD000, State::CHAR_BUFFER_SIZE },
        { 0xEF00, 68 * 64 },
    };
    const std::vector<vchar64::ViceMapCandidate> candidates
        = vchar64::ScanViceMapCandidates(ram.data(), 67, excludes, 12);
    QVERIFY(!candidates.empty());

    bool found_rambo_e000_w16 = false;
    for (const vchar64::ViceMapCandidate& cand : candidates) {
        if (cand.address == 0xE000U && cand.width == 16 && cand.height == 238) {
            found_rambo_e000_w16 = true;
            break;
        }
    }
    QVERIFY2(found_rambo_e000_w16, "Expected Rambo $E000 (16x238) candidate from ScanViceMapCandidates()");

    vchar64::vice::ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = 0xD000U;
    cfg.screenRamAddress = sr_addr;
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

    vic_regs[0x21U] = 11U;
    vic_regs[0x22U] = 0U;
    vic_regs[0x23U] = 8U;

    State state;
    const vchar64::Result<vchar64::ImportReport> rip_res = vchar64::vice::RipFromViceSnapshot(
        state,
        ram.data(),
        cram.data(),
        vic_regs.data(),
        cfg);
    QVERIFY2(rip_res.isOk(), qPrintable(rip_res.errorMessage()));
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

    const QImage overview = vchar64::RenderViceMapOverview(state, /*maxPixelsPerChar=*/2, /*maxOutputDim=*/2048);
    QVERIFY(!overview.isNull());
    QVERIFY(overview.width() <= 2048 && overview.height() <= 2048);
    QCOMPARE(overview.width(), 16 * 8);
    QCOMPARE(overview.height(), 238 * 8);

    const vchar64::ViceTileMicroAtlas atlas = vchar64::BuildViceTileMicroAtlas(state);
    QCOMPARE(atlas.tiles.size(), size_t { 68U });
    const QImage thumb = vchar64::RenderViceMapCandidateThumbnail(
        atlas,
        ram.data(),
        0xE000U,
        16,
        238,
        vchar64::vice::ViceMapLayout::kRowMajorFlipY,
        false,
        136,
        96);
    QVERIFY(!thumb.isNull());
    QVERIFY(thumb.width() >= 24 && thumb.width() <= 136);
    QVERIFY(thumb.height() >= 24 && thumb.height() <= 96);
}

void TestViceStudio::testViceExtendedTileMapColorsAndMaterialsRip()
{
    std::vector<uint8_t> ram(65536U, 0U);
    std::array<uint8_t, 1024> cram { };
    std::array<uint8_t, 64> vic_regs { };

    for (int t = 0; t < 4; ++t) {
        ram[static_cast<size_t>(0x3000 + 0 * 4 + t)] = static_cast<uint8_t>(10 + t);
        ram[static_cast<size_t>(0x3000 + 1 * 4 + t)] = static_cast<uint8_t>(20 + t);
        ram[static_cast<size_t>(0x3000 + 2 * 4 + t)] = static_cast<uint8_t>(30 + t);
        ram[static_cast<size_t>(0x3000 + 3 * 4 + t)] = static_cast<uint8_t>(40 + t);
    }

    for (int i = 0; i < 256; ++i) {
        const uint8_t color = static_cast<uint8_t>((i + 1) & 0x0F);
        const uint8_t material = static_cast<uint8_t>((i + 3) & 0x0F);
        ram[static_cast<size_t>(0x3800 + i)] = static_cast<uint8_t>((material << 4U) | color);
    }

    const std::array<uint16_t, 6> col_major_cells { 1U, 2U, 3U, 0U, 2U, 1U };
    for (size_t i = 0U; i < col_major_cells.size(); ++i) {
        ram[0x4000U + i * 2U] = static_cast<uint8_t>(col_major_cells[i] & 0xFFU);
        ram[0x4000U + i * 2U + 1U] = static_cast<uint8_t>((col_major_cells[i] >> 8U) & 0xFFU);
    }

    vchar64::vice::ViceRipConfig cfg;
    cfg.useTileTable = true;
    cfg.tileTableAddress = 0x3000U;
    cfg.tileSize = QSize(2, 2);
    cfg.tileCount = 4;
    cfg.tileLayout = vchar64::vice::ViceTileLayout::kPlanarRowMajor;
    cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    cfg.tileOrCharColorRamAddress = 0x3800;
    cfg.charMaterialsRamAddress = 0x3800;
    cfg.charMaterialsHighNibble = true;
    cfg.mapRamAddress = 0x4000;
    cfg.mapSize = QSize(3, 2);
    cfg.mapLayout = vchar64::vice::ViceMapLayout::kColumnMajor;
    cfg.map16BitLE = true;

    State state;
    const vchar64::Result<vchar64::ImportReport> res = vchar64::vice::RipFromViceSnapshot(
        state,
        ram.data(),
        cram.data(),
        vic_regs.data(),
        cfg);
    QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));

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
    const State::TileProperties orig_props = target.getTileProperties();
    const std::vector<uint8_t> orig_materials = target.charMaterials();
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

    const vchar64::ViceMergeCompatibility compat = vchar64::CheckViceMergeCompatibility(target, payload);
    QVERIFY(compat.canMergeTileset);
    QVERIFY(compat.canMergeMaterials);
    QVERIFY(!compat.canMergeMap);
    QVERIFY(compat.canMergeMapIfTilesetImported);

    vchar64::ViceMergeSelection map_only_sel;
    map_only_sel.importMap = true;
    QVERIFY(!vchar64::ApplyViceMergeToState(target, payload, map_only_sel).isOk());
    QCOMPARE(target.undoStack()->count(), 0);

    vchar64::ViceMergeSelection full_sel;
    full_sel.importCharset = true;
    full_sel.importTileset = true;
    full_sel.importMaterials = true;
    full_sel.importMap = true;
    full_sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
    full_sel.newMapName = QStringLiteral("Rambo");

    const vchar64::Result<vchar64::ImportReport> merged
        = vchar64::ApplyViceMergeToState(target, payload, full_sel);
    QVERIFY2(merged.isOk(), qPrintable(merged.errorMessage()));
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

    vchar64::ViceMergeSelection noop_sel;
    noop_sel.importTileset = true;
    noop_sel.importMaterials = true;
    const vchar64::Result<vchar64::ImportReport> noop_res
        = vchar64::ApplyViceMergeToState(target, payload, noop_sel);
    QVERIFY2(noop_res.isOk(), qPrintable(noop_res.errorMessage()));
    QCOMPARE(target.undoStack()->count(), 1);

    target.undo();
    QCOMPARE(target.getTileProperties(), orig_props);
    QCOMPARE(target.charMaterials(), orig_materials);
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
        c128_2bank[11 + 0x0100] = static_cast<char>(0xA1U); // Bank 0 signature
        c128_2bank[11 + 0xFFFF] = static_cast<char>(0xB2U);
        c128_2bank[11 + 65536 + 0x0200] = static_cast<char>(0xC3U); // Bank 1 signature
        c128_2bank[11 + 65536 + 0xFFFE] = static_cast<char>(0xD4U);

        QByteArray snap = MakeViceHeaderPrefix("C128");
        AppendViceModule(snap, "C128MEM", c128_2bank);
        AppendViceModule(snap, "CIA2", cia2_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto loaded = vchar64::vice::ViceSnapshot::loadFromDevice(buf, QStringLiteral("c128_2bank.vsf"));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshot& s = *loaded.value();
        QCOMPARE(s.ramBankCount(), 2);
        QCOMPARE(s.info().isC128, true);
        QCOMPARE(s.isLiveCapture(), false);
        QCOMPARE(s.sourceLabel(), QStringLiteral("c128_2bank.vsf"));
        QCOMPARE(s.isRamBankNonEmpty(0), true);
        QCOMPARE(s.isRamBankNonEmpty(1), true);
        QCOMPARE(s.isRamBankNonEmpty(2), false);
        QCOMPARE(s.isRamBankNonEmpty(-1), false);
        QCOMPARE(s.ramBankData(0)[0x0100], static_cast<uint8_t>(0xA1U));
        QCOMPARE(s.ramBankData(0)[0xFFFF], static_cast<uint8_t>(0xB2U));
        QCOMPARE(s.ramBankData(1)[0x0200], static_cast<uint8_t>(0xC3U));
        QCOMPARE(s.ramBankData(1)[0xFFFE], static_cast<uint8_t>(0xD4U));
        QCOMPARE(s.colorRam()[0], static_cast<uint8_t>(0x09U));
    }

    // 2. Real 4-bank (256 KiB) C128 fixture (tests/the_race_128_vice3.vsf) + Bank 1 non-zero count.
    {
        const QString c128_path = SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf"));
        QVERIFY2(QFileInfo::exists(c128_path), qPrintable(c128_path));
        const auto loaded = vchar64::vice::ViceSnapshot::loadFromFile(c128_path);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const vchar64::vice::ViceSnapshot& s = *loaded.value();
        QCOMPARE(s.ramBankCount(), 4);
        QCOMPARE(s.info().isC128, true);
        QCOMPARE(s.isLiveCapture(), false);
        QCOMPARE(s.isRamBankNonEmpty(0), true);
        QCOMPARE(s.isRamBankNonEmpty(1), true);

        const uint8_t* const bank1 = s.ramBankData(1);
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
        c128_4bank[11 + 0x0010] = static_cast<char>(0x11U); // Bank 0
        c128_4bank[11 + 65536 + 0x0020] = static_cast<char>(0x22U); // Bank 1
        // Bank 2 stays all zero
        c128_4bank[11 + 3 * 65536 + 0x0030] = static_cast<char>(0x44U); // Bank 3

        QByteArray snap = MakeViceHeaderPrefix("C128");
        AppendViceModule(snap, "C128MEM", c128_4bank);
        AppendViceModule(snap, "CIA2", cia2_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto loaded = vchar64::vice::ViceSnapshot::loadFromDevice(buf);
        QVERIFY(loaded.isOk());
        const vchar64::vice::ViceSnapshot& s = *loaded.value();
        QCOMPARE(s.ramBankCount(), 4);
        QCOMPARE(s.isRamBankNonEmpty(0), true);
        QCOMPARE(s.isRamBankNonEmpty(1), true);
        QCOMPARE(s.isRamBankNonEmpty(2), false);
        QCOMPARE(s.isRamBankNonEmpty(3), true);
        QCOMPARE(s.ramBankData(3)[0x0030], static_cast<uint8_t>(0x44U));
    }

    // 3. Truncated C128MEM rejection: 64 bytes AND 131,082 bytes (1 byte short of 2 banks).
    for (const qsizetype bad_size : { qsizetype { 64 }, static_cast<qsizetype>(vchar64::vice::kMinC128MemPayloadBytes - 1) }) {
        QByteArray snap = MakeViceHeaderPrefix("C128");
        AppendViceModule(snap, "C128MEM", QByteArray(bad_size, '\x55'));
        AppendViceModule(snap, "CIA2", cia2_payload);
        AppendViceModule(snap, "VIC-II", vic2_payload);

        QBuffer buf(&snap);
        const auto loaded = vchar64::vice::ViceSnapshot::loadFromDevice(buf);
        QVERIFY(!loaded.isOk());
        QCOMPARE(loaded.error().code, vchar64::ErrorCode::CorruptViceSnapshot);

        // Atomic zero-mutation failure via ParseViceSnapshotToBuffers.
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0x7EU);
        std::array<uint8_t, 1024> cram { };
        std::array<uint8_t, 64> vregs { };
        uint16_t cs_addr = 0x1234U;
        uint16_t sr_addr = 0x5678U;
        vchar64::vice::ViceSnapshotInfo sentinel { };
        sentinel.vicBank = 2U;
        QBuffer buf2(&snap);
        const auto parsed = vchar64::vice::ParseViceSnapshotToBuffers(
            buf2, ram->data(), &cs_addr, &sr_addr, cram.data(), vregs.data(), &sentinel);
        QVERIFY(!parsed.isOk());
        QCOMPARE(parsed.error().code, vchar64::ErrorCode::CorruptViceSnapshot);
        QCOMPARE((*ram)[0], static_cast<uint8_t>(0x7EU));
        QCOMPARE(cs_addr, static_cast<uint16_t>(0x1234U));
        QCOMPARE(sr_addr, static_cast<uint16_t>(0x5678U));
        QCOMPARE(sentinel.vicBank, static_cast<uint8_t>(2U));
    }

    // 4. ViceSnapshot::fromRawMemory(...) (Phase 2 Contract Readiness).
    {
        // 4a. Valid 1-bank C64 dump with Bitmap Multicolor, CIA2 bank 1, SEUCK signature, and unmasked Color RAM.
        std::vector<std::array<uint8_t, 65536>> banks(1U);
        banks[0].fill(0U);
        static constexpr char kSeuckSig[] = "PRESS FIRE TO COMMENCE SUPADEATH";
        std::memcpy(&banks[0][0x3FDC], kSeuckSig, sizeof(kSeuckSig) - 1U);
        banks[0][0x2000] = 0xE7U;

        std::array<uint8_t, 1024> cram { };
        cram.fill(0xF5U);
        std::array<uint8_t, 64> vregs { };
        vregs[0x11] = 0x3BU; // BMM=1, ECM=0
        vregs[0x16] = 0x18U; // MCM=1
        vregs[0x18] = 0x1CU; // Bitmap offset $2000, Screen offset $0400

        const auto live_c64 = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks,
            cram,
            vregs,
            /*cia2Ora=*/0x02U, // Bank 1 ($4000)
            /*isC128=*/false,
            QStringLiteral("VICE Live"));
        QVERIFY2(live_c64.isOk(), qPrintable(live_c64.isOk() ? QString() : live_c64.errorMessage()));
        const vchar64::vice::ViceSnapshot& s = *live_c64.value();
        QCOMPARE(s.isLiveCapture(), true);
        QCOMPARE(s.ramBankCount(), 1);
        QCOMPARE(s.sourceLabel(), QStringLiteral("VICE Live"));
        QCOMPARE(s.info().isC128, false);
        QCOMPARE(s.info().isSeuck, true);
        QCOMPARE(s.info().vicBank, static_cast<uint8_t>(1U));
        QCOMPARE(s.info().detectedBitmapMode, true);
        QCOMPARE(s.info().detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(s.info().detectedBitmapAddress, static_cast<uint16_t>(0x6000U));
        QCOMPARE(s.info().detectedCharsetAddress, static_cast<uint16_t>(0xF800U));
        QCOMPARE(s.info().detectedScreenRamAddress, static_cast<uint16_t>(0xEC00U));
        for (const uint8_t color_byte : s.colorRam()) {
            QCOMPARE(color_byte, static_cast<uint8_t>(0x05U));
        }

        // Non-SEUCK C64 live dump verifies exact $D018 charset/screen decoding parity.
        banks[0][0x3FDC] = 0x00U;
        vregs[0x11] = 0x1BU; // Text mode
        vregs[0x16] = 0x18U; // Text Multicolor
        vregs[0x18] = 0x26U; // Screen = bank + $0800, Charset = bank + $1800
        const auto live_text = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks, cram, vregs, 0x01U, false, QStringLiteral("Live Text"));
        QVERIFY(live_text.isOk());
        QCOMPARE(live_text.value()->info().isSeuck, false);
        QCOMPARE(live_text.value()->info().vicBank, static_cast<uint8_t>(2U)); // $8000
        QCOMPARE(live_text.value()->info().detectedVideoMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        QCOMPARE(live_text.value()->info().detectedCharsetAddress, static_cast<uint16_t>(0x9800U));
        QCOMPARE(live_text.value()->info().detectedScreenRamAddress, static_cast<uint16_t>(0x8800U));

        // 4b. Valid 2-bank and 4-bank C128 live dumps.
        std::vector<std::array<uint8_t, 65536>> banks2(2U);
        banks2[0].fill(0U);
        banks2[1].fill(0U);
        banks2[1][42] = 0x99U;
        const auto live_c128_2 = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks2, cram, vregs, 0x03U, true, QStringLiteral("C128 Live 2B"));
        QVERIFY(live_c128_2.isOk());
        QCOMPARE(live_c128_2.value()->ramBankCount(), 2);
        QCOMPARE(live_c128_2.value()->info().isC128, true);
        QCOMPARE(live_c128_2.value()->isRamBankNonEmpty(0), false);
        QCOMPARE(live_c128_2.value()->isRamBankNonEmpty(1), true);

        std::vector<std::array<uint8_t, 65536>> banks4(4U);
        for (auto& b : banks4) {
            b.fill(0U);
        }
        banks4[0][0] = 1U;
        banks4[3][65535] = 2U;
        const auto live_c128_4 = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks4, cram, vregs, 0x03U, true, QStringLiteral("C128 Live 4B"));
        QVERIFY(live_c128_4.isOk());
        QCOMPARE(live_c128_4.value()->ramBankCount(), 4);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(0), true);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(1), false);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(2), false);
        QCOMPARE(live_c128_4.value()->isRamBankNonEmpty(3), true);

        // 4c. Invalid bank counts (0 and 5) reject with InvalidDimensions.
        const auto bad_empty = vchar64::vice::ViceSnapshot::fromRawMemory(
            { }, cram, vregs, 0x03U, false, QStringLiteral("Empty"));
        QVERIFY(!bad_empty.isOk());
        QCOMPARE(bad_empty.error().code, vchar64::ErrorCode::InvalidDimensions);

        std::vector<std::array<uint8_t, 65536>> banks5(5U);
        const auto bad_five = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks5, cram, vregs, 0x03U, true, QStringLiteral("TooMany"));
        QVERIFY(!bad_five.isOk());
        QCOMPARE(bad_five.error().code, vchar64::ErrorCode::InvalidDimensions);

        // 5. ViceSnapshot overload of RipFromViceSnapshot: verifies ramBank=1 selection,
        //    palette override application, AND unconditional PEN_FOREGROUND reset when
        //    re-ripping onto the same State with overrides cleared (no stale PEN_FOREGROUND leak).
        banks2[0][0x2000] = 0xAAU;
        banks2[1][0x2000] = 0x55U;
        vregs[0x21] = 0x02U;
        vregs[0x22] = 0x03U;
        vregs[0x23] = 0x04U;
        vregs[0x24] = 0x05U;
        const auto rip_snap_res = vchar64::vice::ViceSnapshot::fromRawMemory(
            banks2, cram, vregs, 0x03U, true, QStringLiteral("C128 Rip Target"));
        QVERIFY(rip_snap_res.isOk());

        State reused_state;
        vchar64::vice::ViceRipConfig bank1_cfg;
        bank1_cfg.ramBank = 1;
        bank1_cfg.charsetOrBitmapAddress = 0x2000U;
        bank1_cfg.screenRamAddress = 0x0400U;
        bank1_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
        bank1_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);

        vchar64::vice::VicePaletteOverrides pal_override;
        pal_override.vicBgColors = std::array<uint8_t, 4> { 9U, 8U, 7U, 6U };
        pal_override.globalForeground = 14U;

        const auto rip1 = vchar64::vice::RipFromViceSnapshot(
            reused_state, *rip_snap_res.value(), bank1_cfg, pal_override);
        QVERIFY2(rip1.isOk(), qPrintable(rip1.isOk() ? QString() : rip1.errorMessage()));
        QCOMPARE(reused_state.getCharsetBuffer()[0], static_cast<uint8_t>(0x55U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND), static_cast<uint8_t>(9U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR1), static_cast<uint8_t>(8U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR2), static_cast<uint8_t>(7U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND3), static_cast<uint8_t>(6U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_FOREGROUND), static_cast<uint8_t>(14U));

        // Re-rip onto the SAME State with ramBank = 0 and empty overrides: PEN_FOREGROUND MUST reset.
        bank1_cfg.ramBank = 0;
        const auto rip2 = vchar64::vice::RipFromViceSnapshot(
            reused_state, *rip_snap_res.value(), bank1_cfg, vchar64::vice::VicePaletteOverrides { });
        QVERIFY2(rip2.isOk(), qPrintable(rip2.isOk() ? QString() : rip2.errorMessage()));
        QCOMPARE(reused_state.getCharsetBuffer()[0], static_cast<uint8_t>(0xAAU));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND), static_cast<uint8_t>(2U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR1), static_cast<uint8_t>(3U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_MULTICOLOR2), static_cast<uint8_t>(4U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_BACKGROUND3), static_cast<uint8_t>(5U));
        QCOMPARE(reused_state.getColorForPen(State::PEN_FOREGROUND), State::TILE_COLORS_DEFAULT);
    }
}

void TestViceStudio::testViceMergePreservePreprojectedEntityCoordsAndMapScanCancel()
{
    // 1. preservePreprojectedEntityCoords = true prevents PrepareEntityMerge() from overwriting
    //    cropped entity coords with uncropped spriteMeta.vicX / vicY, while still clamping OOB coords.
    {
        State target;
        target.clearUndoStack();

        vchar64::ViceMergePayload payload;
        payload.mapSize = QSize(12, 10);
        payload.mapCells.assign(12U * 10U, 3U);
        payload.colorCells.assign(12U * 10U, 0x0EU);
        payload.sprites.sprites.resize(2U);
        payload.sprites.sprites[0].name = QStringLiteral("CroppedHero");
        payload.sprites.sprites[1].name = QStringLiteral("ClampedEnemy");

        vchar64::vice::ViceSpriteMeta meta0;
        meta0.hwIndex = 0;
        meta0.vicX = 200; // Uncropped projection on 1x1 tiles would be (200 - 24 + 12) / 8 = 23 -> clamps to 11
        meta0.vicY = 180; // Uncropped projection would be (180 - 50 + 10) / 8 = 17 -> clamps to 9
        vchar64::vice::ViceSpriteMeta meta1;
        meta1.hwIndex = 1;
        meta1.vicX = 60;
        meta1.vicY = 70;
        payload.spriteMeta = { meta0, meta1 };

        vchar64::EntityType et0;
        et0.typeId = 0U;
        et0.name = QStringLiteral("Hero");
        et0.spriteIndex = 0;
        vchar64::EntityType et1;
        et1.typeId = 1U;
        et1.name = QStringLiteral("Enemy");
        et1.spriteIndex = 1;
        payload.entityTypes = { et0, et1 };
        payload.entityLayer.entities = {
            vchar64::MapEntity { 2U, 2U, 0U, { } }, // Shifted cropped coord (must NOT be overwritten!)
            vchar64::MapEntity { 50U, 50U, 1U, { } }, // Out-of-bounds coord (must clamp to 11, 9)
        };
        payload.preservePreprojectedEntityCoords = true;

        vchar64::ViceMergeSelection sel;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        sel.newMapName = QStringLiteral("Cropped");
        sel.importSprites = true;
        sel.importEntities = true;

        const vchar64::Result<vchar64::ImportReport> res = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));
        QCOMPARE(target.entityLayer(1).entities.size(), size_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[0].x, uint16_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[0].y, uint16_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[1].x, uint16_t { 11U });
        QCOMPARE(target.entityLayer(1).entities[1].y, uint16_t { 9U });

        // Undo & Redo preserve exact cropped map + entity coordinates.
        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        QVERIFY(target.entityTypes().empty());
        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));
        QCOMPARE(target.entityLayer(1).entities[0].x, uint16_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[0].y, uint16_t { 2U });

        // Contrast: with preservePreprojectedEntityCoords = false, vicX/vicY re-projects as before.
        State uncropped_target;
        uncropped_target.clearUndoStack();
        vchar64::ViceMergePayload uncropped_payload = payload;
        uncropped_payload.preservePreprojectedEntityCoords = false;
        const vchar64::Result<vchar64::ImportReport> res2
            = vchar64::ApplyViceMergeToState(uncropped_target, uncropped_payload, sel);
        QVERIFY2(res2.isOk(), qPrintable(res2.errorMessage()));
        QCOMPARE(uncropped_target.entityLayer(1).entities[0].x, uint16_t { 11U });
        QCOMPARE(uncropped_target.entityLayer(1).entities[0].y, uint16_t { 9U });
    }

    // 2. Cooperative cancellation in ScanViceMapCandidates().
    {
        const QString rambo_path = SourcePath(QStringLiteral("tests/rambo.vsf"));
        const auto snap_res = vchar64::vice::ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY(snap_res.isOk());
        const uint8_t* const ram = snap_res.value()->ramBankData(0);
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
}

void TestViceStudio::testViceRipRecipeV1V2SerializationAndAdversarialJson()
{
    // 1. Legacy v1 deserialization (both absent schemaVersion and schemaVersion == 1):
    //    exact fgMode UI index -> State::ForegroundColorMode swap mapping (0 <-> 2).
    const std::array<std::pair<int, State::ForegroundColorMode>, 4> kFgMapping { {
        { 0, State::FOREGROUND_COLOR_PER_CHAR },
        { 1, State::FOREGROUND_COLOR_PER_TILE },
        { 2, State::FOREGROUND_COLOR_GLOBAL },
        { 3, State::FOREGROUND_COLOR_PER_CHAR_DEF },
    } };
    for (const bool include_v1_tag : { false, true }) {
        for (const auto& [legacy_fg, expected_enum] : kFgMapping) {
            QJsonObject obj;
            if (include_v1_tag) {
                obj.insert(QStringLiteral("schemaVersion"), 1);
            }
            obj.insert(QStringLiteral("charsetAddr"), 0x2000);
            obj.insert(QStringLiteral("screenAddr"), 0x0400);
            obj.insert(QStringLiteral("charMode"), 1);
            obj.insert(QStringLiteral("fgMode"), legacy_fg);
            obj.insert(QStringLiteral("pictureRip"), false);
            obj.insert(QStringLiteral("spriteMode"), 0);

            const auto decoded = vchar64::vice::DeserializeViceRipRecipe(obj);
            QVERIFY2(decoded.isOk(), qPrintable(decoded.isOk() ? QString() : decoded.errorMessage()));
            QCOMPARE(decoded.value().config.foregroundColorMode, static_cast<uint8_t>(expected_enum));
            QCOMPARE(decoded.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            QCOMPARE(decoded.value().importSprites, false);
            QCOMPARE(decoded.value().config.spriteMode, vchar64::vice::ViceSpriteRipMode::kNone);
            QVERIFY(!vchar64::vice::RecipeRequiresUnalignedAddresses(decoded.value().config));
        }
    }

    // Legacy v1 pictureRip + charMode (0=Bitmap Hi-Res, 1=Bitmap MC) and spriteMode 1/2.
    {
        QJsonObject bmp_hr;
        bmp_hr.insert(QStringLiteral("pictureRip"), true);
        bmp_hr.insert(QStringLiteral("charMode"), 0);
        bmp_hr.insert(QStringLiteral("spriteMode"), 1);
        bmp_hr.insert(QStringLiteral("charsetAddr"), 0x1235);
        bmp_hr.insert(QStringLiteral("screenAddr"), 0x0503);
        const auto r_hr = vchar64::vice::DeserializeViceRipRecipe(bmp_hr);
        QVERIFY(r_hr.isOk());
        QCOMPARE(r_hr.value().config.pictureRipMode, true);
        QCOMPARE(r_hr.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES));
        QCOMPARE(r_hr.value().importSprites, true);
        QCOMPARE(r_hr.value().config.spriteMode, vchar64::vice::ViceSpriteRipMode::kActiveVicSprites);
        QVERIFY(vchar64::vice::RecipeRequiresUnalignedAddresses(r_hr.value().config));

        QJsonObject bmp_mc;
        bmp_mc.insert(QStringLiteral("pictureRip"), true);
        bmp_mc.insert(QStringLiteral("charMode"), 1);
        bmp_mc.insert(QStringLiteral("spriteMode"), 2);
        const auto r_mc = vchar64::vice::DeserializeViceRipRecipe(bmp_mc);
        QVERIFY(r_mc.isOk());
        QCOMPARE(r_mc.value().config.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(r_mc.value().importSprites, true);
        QCOMPARE(r_mc.value().config.spriteMode, vchar64::vice::ViceSpriteRipMode::kRamBank);
    }

    // 2. Schema v2 serialization emits schemaVersion == 2 + all 16 legacy keys + v2 fields, and round-trips losslessly.
    {
        vchar64::vice::ViceRipRecipe recipe;
        recipe.config.ramBank = 1;
        recipe.config.charsetOrBitmapAddress = 0xD000U;
        recipe.config.screenRamAddress = 0x4000U;
        recipe.config.colorRamAddress = 0x9001;
        recipe.config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        recipe.config.pictureRipMode = false;
        recipe.config.useTileTable = true;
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
        recipe.config.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
        recipe.config.spriteBankAddress = 0x5440U;
        recipe.config.spriteCount = 135;
        recipe.config.spriteBankMulticolor = true;
        recipe.config.placeActiveSpritesAsEntities = false;
        recipe.config.autoPairSpriteOverlays = false;
        recipe.paletteOverrides.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 6U };
        recipe.paletteOverrides.spriteMulticolors = std::array<uint8_t, 2> { 1U, 0U };
        recipe.paletteOverrides.globalForeground = 14U;
        recipe.importSprites = false; // Must write legacy spriteMode == 0 while preserving spriteSourceMode == kRamBank!
        recipe.importEntities = false;
        recipe.autoPairOverlays = false;

        const QJsonObject json = vchar64::vice::SerializeViceRipRecipe(recipe);
        QCOMPARE(json.value(QStringLiteral("schemaVersion")).toInt(-1), 2);
        QCOMPARE(json.value(QStringLiteral("fgMode")).toInt(-1), 2); // GLOBAL -> legacy UI index 2!
        QCOMPARE(json.value(QStringLiteral("spriteMode")).toInt(-1), 0); // !importSprites -> legacy spriteMode 0!
        QCOMPARE(json.value(QStringLiteral("ramBank")).toInt(-1), 1);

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
            QVERIFY2(json.contains(QLatin1String(key)), key);
        }

        const QByteArray encoded = vchar64::vice::SerializeViceRipRecipeJson(recipe, /*compact=*/false);
        const auto decoded = vchar64::vice::DeserializeViceRipRecipeJson(encoded);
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
        recipe.config.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
        recipe.config.placeActiveSpritesAsEntities = true;
        recipe.importSprites = true;
        recipe.importEntities = true;

        const auto round_trip = vchar64::vice::DeserializeViceRipRecipe(
            vchar64::vice::SerializeViceRipRecipe(recipe));
        QVERIFY(round_trip.isOk());
        QCOMPARE(round_trip.value(), recipe);
    }

    // 3. Adversarial JSON handling: empty object, malformed JSON, out-of-range values, bad schemaVersion.
    {
        const auto empty_res = vchar64::vice::DeserializeViceRipRecipe(QJsonObject { });
        QVERIFY(empty_res.isOk());
        QCOMPARE(empty_res.value().config.ramBank, 0);
        QCOMPARE(empty_res.value().config.charsetOrBitmapAddress, static_cast<uint16_t>(0x2000U));

        const auto bad_json = vchar64::vice::DeserializeViceRipRecipeJson(QByteArrayLiteral("{broken json"));
        QVERIFY(!bad_json.isOk());
        QCOMPARE(bad_json.error().code, vchar64::ErrorCode::UnsupportedFormat);

        const auto array_json = vchar64::vice::DeserializeViceRipRecipeJson(QByteArrayLiteral("[1, 2, 3]"));
        QVERIFY(!array_json.isOk());
        QCOMPARE(array_json.error().code, vchar64::ErrorCode::UnsupportedFormat);
        QVERIFY(array_json.errorMessage().contains(QStringLiteral("root must be an object")));
        QVERIFY(!array_json.errorMessage().contains(QStringLiteral("no error"), Qt::CaseInsensitive));

        QJsonObject bad_ver;
        bad_ver.insert(QStringLiteral("schemaVersion"), 99);
        const auto bad_ver_res = vchar64::vice::DeserializeViceRipRecipe(bad_ver);
        QVERIFY(!bad_ver_res.isOk());
        QCOMPARE(bad_ver_res.error().code, vchar64::ErrorCode::UnsupportedVersion);

        QJsonObject clamped_obj;
        clamped_obj.insert(QStringLiteral("schemaVersion"), 2);
        clamped_obj.insert(QStringLiteral("charsetAddr"), -5);
        clamped_obj.insert(QStringLiteral("screenAddr"), 0x20000);
        clamped_obj.insert(QStringLiteral("tileW"), 0);
        clamped_obj.insert(QStringLiteral("tileH"), 99);
        clamped_obj.insert(QStringLiteral("ramBank"), 99);
        QJsonObject bad_crop;
        bad_crop.insert(QStringLiteral("x"), 0);
        bad_crop.insert(QStringLiteral("y"), 0);
        bad_crop.insert(QStringLiteral("w"), 0);
        bad_crop.insert(QStringLiteral("h"), -4);
        clamped_obj.insert(QStringLiteral("mapCropRect"), bad_crop);
        QJsonObject bad_pal;
        bad_pal.insert(QStringLiteral("d021"), 255);
        bad_pal.insert(QStringLiteral("d022"), -10);
        bad_pal.insert(QStringLiteral("d025"), 999);
        bad_pal.insert(QStringLiteral("globalFg"), 255);
        clamped_obj.insert(QStringLiteral("paletteOverrides"), bad_pal);

        const auto clamped_res = vchar64::vice::DeserializeViceRipRecipe(clamped_obj);
        QVERIFY(clamped_res.isOk());
        const vchar64::vice::ViceRipRecipe& r = clamped_res.value();
        QCOMPARE(r.config.charsetOrBitmapAddress, static_cast<uint16_t>(0x0000U));
        QCOMPARE(r.config.screenRamAddress, static_cast<uint16_t>(0xFFFFU));
        QCOMPARE(r.config.tileSize.width(), 1);
        QCOMPARE(r.config.tileSize.height(), State::MAX_TILE_HEIGHT);
        QCOMPARE(r.config.ramBank, vchar64::vice::kMaxC128RamBanks - 1);
        QVERIFY(!r.config.mapCropRect.has_value());
        QVERIFY(r.paletteOverrides.vicBgColors.has_value());
        QCOMPARE((*r.paletteOverrides.vicBgColors)[0], static_cast<uint8_t>(15U));
        QCOMPARE((*r.paletteOverrides.vicBgColors)[1], static_cast<uint8_t>(0U));
        QVERIFY(r.paletteOverrides.spriteMulticolors.has_value());
        QCOMPARE((*r.paletteOverrides.spriteMulticolors)[0], static_cast<uint8_t>(15U));
        QVERIFY(r.paletteOverrides.globalForeground.has_value());
        QCOMPARE(*r.paletteOverrides.globalForeground, static_cast<uint8_t>(15U));

        QJsonObject neg_bank;
        neg_bank.insert(QStringLiteral("ramBank"), -1);
        const auto neg_bank_res = vchar64::vice::DeserializeViceRipRecipe(neg_bank);
        QVERIFY(neg_bank_res.isOk());
        QCOMPARE(neg_bank_res.value().config.ramBank, 0);
    }
}

void TestViceStudio::testViceMemoryAnalyzerSevenSnapshotAccuracyMatrix()
{
    using vchar64::vice::CharsetDiscovery;
    using vchar64::vice::MapDiscovery;
    using vchar64::vice::MemoryRegionKind;
    using vchar64::vice::SpriteBankDiscovery;
    using vchar64::vice::ViceAnalysisResult;
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceMapScanResult;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::VicRegisterCluster;

    auto find_charset = [](const ViceAnalysisResult& analysis, uint16_t addr) -> const CharsetDiscovery* {
        for (const CharsetDiscovery& item : analysis.charsets) {
            if (item.address == addr) {
                return &item;
            }
        }
        return nullptr;
    };

    auto find_sprite_bank = [](const ViceAnalysisResult& analysis, uint16_t start_addr, uint32_t end_addr)
        -> const SpriteBankDiscovery* {
        for (const SpriteBankDiscovery& item : analysis.spriteBanks) {
            if (item.startAddress == start_addr && item.endAddress == end_addr) {
                return &item;
            }
        }
        return nullptr;
    };

    auto find_cluster = [](const ViceAnalysisResult& analysis, uint16_t code_addr) -> const VicRegisterCluster* {
        for (const VicRegisterCluster& item : analysis.vicClusters) {
            if (item.codeAddress == code_addr) {
                return &item;
            }
        }
        return nullptr;
    };

    auto find_map = [](const std::vector<MapDiscovery>& maps, uint16_t addr, int width, int height)
        -> const MapDiscovery* {
        for (const MapDiscovery& item : maps) {
            if (item.address == addr && item.width == width && item.height == height) {
                return &item;
            }
        }
        return nullptr;
    };

    // 1. bluemax.vsf (C64, Active $2000 MC)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/bluemax.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x2000U });
        QCOMPARE(analysis.activeVic.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x2000U });
        QVERIFY(analysis.charsets[0].isActiveVic);
        QVERIFY(find_charset(analysis, 0x3000U) != nullptr);

        const SpriteBankDiscovery* const sp_bank = find_sprite_bank(analysis, 0x3800U, 0x3B80U);
        QVERIFY(sp_bank != nullptr);
        QCOMPARE(sp_bank->spriteCount, 14);
        QCOMPARE(sp_bank->padZeroRatio, 1.0);

        const VicRegisterCluster* const cl_sp = find_cluster(analysis, 0x482CU);
        QVERIFY(cl_sp != nullptr);
        QCOMPARE(cl_sp->d025, std::optional<uint8_t> { 2U });
        QCOMPARE(cl_sp->d026, std::optional<uint8_t> { 0U });

        const VicRegisterCluster* const cl_vic = find_cluster(analysis, 0x7109U);
        QVERIFY(cl_vic != nullptr);
        QCOMPARE(cl_vic->d018, std::optional<uint8_t> { 0x1CU });

        QCOMPARE(analysis.pageMap[0x20], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[analysis.activeVic.screenRamAddress / 256U], MemoryRegionKind::kScreenRam);
    }

    // 2. boulder_dash.vsf (C64, Active $3000 MC pinned #1, 0 6502 clusters)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/boulder_dash.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x3000U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x3000U });
        QVERIFY(analysis.charsets[0].isActiveVic);
        QVERIFY(find_charset(analysis, 0x3800U) != nullptr);
        QVERIFY(find_charset(analysis, 0x6800U) != nullptr);
        QVERIFY(find_charset(analysis, 0x2000U) != nullptr);

        const SpriteBankDiscovery* const bank1 = find_sprite_bank(analysis, 0x4040U, 0x4780U);
        QVERIFY(bank1 != nullptr);
        QCOMPARE(bank1->spriteCount, 29);
        const SpriteBankDiscovery* const bank2 = find_sprite_bank(analysis, 0x66C0U, 0x6900U);
        QVERIFY(bank2 != nullptr);
        QCOMPARE(bank2->spriteCount, 9);

        QVERIFY(analysis.vicClusters.empty());
        QCOMPARE(analysis.pageMap[0x30], MemoryRegionKind::kCharset);
    }

    // 3. rambo.vsf (C64, Active $7800 ECM, hidden $D000 MC charset, $5440 sprites, $1745/$1705 6502, Pass A & B maps)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x7800U });
        QCOMPARE(analysis.activeVic.characterMode, static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));

        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x7800U });
        QVERIFY(analysis.charsets[0].isActiveVic);

        const CharsetDiscovery* const cs_d000 = find_charset(analysis, 0xD000U);
        QVERIFY(cs_d000 != nullptr);
        QVERIFY(cs_d000->multicolorHint);

        // Must reject $E000/$E800 world map and $F000/$F800 tile table slots as charsets.
        QCOMPARE(find_charset(analysis, 0xE000U), nullptr);
        QCOMPARE(find_charset(analysis, 0xE800U), nullptr);
        QCOMPARE(find_charset(analysis, 0xF000U), nullptr);
        QCOMPARE(find_charset(analysis, 0xF800U), nullptr);

        const SpriteBankDiscovery* const sp_rambo = find_sprite_bank(analysis, 0x5440U, 0x7600U);
        QVERIFY(sp_rambo != nullptr);
        QCOMPARE(sp_rambo->spriteCount, 135);
        QVERIFY(sp_rambo->padZeroRatio >= 0.70);

        const VicRegisterCluster* const cl_pal = find_cluster(analysis, 0x1745U);
        QVERIFY(cl_pal != nullptr);
        QCOMPARE(cl_pal->d021, std::optional<uint8_t> { 11U });
        QCOMPARE(cl_pal->d022, std::optional<uint8_t> { 0U });
        QCOMPARE(cl_pal->d023, std::optional<uint8_t> { 8U });
        QCOMPARE(cl_pal->d025, std::optional<uint8_t> { 1U });
        QCOMPARE(cl_pal->d026, std::optional<uint8_t> { 0U });

        const VicRegisterCluster* const cl_bank = find_cluster(analysis, 0x1705U);
        QVERIFY(cl_bank != nullptr);
        QVERIFY(cl_bank->d018.has_value());
        QVERIFY(cl_bank->dd00.has_value());

        // Pass A multi-threshold (<= 63 and <= 79) isolates BOTH $E770 (16x119) and $E000 (16x238).
        QVERIFY(find_map(analysis.mapDiscoveries, 0xE770U, 16, 119) != nullptr);
        QVERIFY(find_map(analysis.mapDiscoveries, 0xE000U, 16, 238) != nullptr);

        // Pass B (maxTileIndex = 67, excluding $D000 charset & $EF00..$FFFF tile table):
        // verify exact visual crop mapping for kRowMajor vs kRowMajorFlipY.
        const std::vector<std::pair<int, int>> pass_b_excludes {
            { 0xD000, State::CHAR_BUFFER_SIZE },
            { 0xEF00, 68 * 64 },
        };
        const ViceMapScanResult pass_b_rm = vchar64::vice::ScanViceMapDiscoveries(
            *loaded.value(),
            0,
            67,
            ViceMapLayout::kRowMajor,
            pass_b_excludes);
        QVERIFY(!pass_b_rm.wasCanceled);
        const MapDiscovery* const map_rm = find_map(pass_b_rm.mapDiscoveries, 0xE000U, 16, 238);
        QVERIFY(map_rm != nullptr);
        QVERIFY(map_rm->isDuplicateHalf);
        QCOMPARE(map_rm->dominantTile, uint8_t { 0x02U });
        QVERIFY(map_rm->nonDominantPairs >= 32);
        QVERIFY(map_rm->nonDominantMatch >= 0.85);
        QCOMPARE(map_rm->suggestedUniqueCrop, std::optional<QRect> { QRect(0, 0, 16, 119) });

        const ViceMapScanResult pass_b_flipy = vchar64::vice::ScanViceMapDiscoveries(
            *loaded.value(),
            0,
            67,
            ViceMapLayout::kRowMajorFlipY,
            pass_b_excludes);
        QVERIFY(!pass_b_flipy.wasCanceled);
        const MapDiscovery* const map_flipy = find_map(pass_b_flipy.mapDiscoveries, 0xE000U, 16, 238);
        QVERIFY(map_flipy != nullptr);
        QVERIFY(map_flipy->isDuplicateHalf);
        QVERIFY(map_flipy->nonDominantMatch >= 0.85);
        QCOMPARE(map_flipy->suggestedUniqueCrop, std::optional<QRect> { QRect(0, 119, 16, 119) });

        // Empirically verify that QRect(0, 119, 16, 119) under kRowMajorFlipY isolates
        // RAM half 0 ($E000..$E76F), whose bottom visual row (y = 237 -> cropped y = 118)
        // corresponds directly to RAM row 0 ($E000..$E00F).
        vchar64::vice::ViceRipSession flipy_session;
        flipy_session.setSnapshot(loaded.value());
        vchar64::vice::ViceRipConfig rambo_cfg;
        rambo_cfg.charsetOrBitmapAddress = 0xD000U;
        rambo_cfg.screenRamAddress = analysis.activeVic.screenRamAddress;
        rambo_cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
        rambo_cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        rambo_cfg.useTileTable = true;
        rambo_cfg.tileTableAddress = 0xEF00U;
        rambo_cfg.tileSize = QSize(8, 8);
        rambo_cfg.tileCount = 68;
        rambo_cfg.tileLayout = vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
        rambo_cfg.mapRamAddress = 0xE000;
        rambo_cfg.mapSize = QSize(16, 238);
        rambo_cfg.mapLayout = ViceMapLayout::kRowMajorFlipY;
        rambo_cfg.mapCropRect = map_flipy->suggestedUniqueCrop;
        flipy_session.setConfig(rambo_cfg);
        static_cast<void>(flipy_session.syncDirtyStages());

        vchar64::ViceMergeSelection full_sel;
        full_sel.importCharset = true;
        full_sel.importTileset = true;
        full_sel.importMap = true;
        const auto cropped_res = flipy_session.buildFinalizedNewProjectState(full_sel);
        QVERIFY(cropped_res.isOk());
        QCOMPARE(cropped_res.value()->getMapSize(), QSize(16, 119));
        const uint8_t* const rambo_ram = loaded.value()->ramBankData(0);
        for (int x = 0; x < 16; ++x) {
            QCOMPARE(cropped_res.value()->getTileIndexFromMap(QPoint(x, 118)), static_cast<int>(rambo_ram[0xE000 + x]));
            QCOMPARE(cropped_res.value()->getTileIndexFromMap(QPoint(x, 0)), static_cast<int>(rambo_ram[0xE760 + x]));
        }

        QCOMPARE(analysis.pageMap[0x78], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[0xD0], MemoryRegionKind::kCharset);
        QCOMPARE(analysis.pageMap[0x54], MemoryRegionKind::kSpriteBank);
        QCOMPARE(analysis.pageMap[0xE0], MemoryRegionKind::kMapData);
    }

    // 4. seuck_game.vsf (C64, Active $F800 SEUCK)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/seuck_game.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QVERIFY(analysis.activeVic.isSeuck);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0xF800U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0xF800U });

        const SpriteBankDiscovery* const bank1 = find_sprite_bank(analysis, 0x2A00U, 0x3100U);
        QVERIFY(bank1 != nullptr);
        QCOMPARE(bank1->spriteCount, 28);
        const SpriteBankDiscovery* const bank2 = find_sprite_bank(analysis, 0xC7C0U, 0xCCC0U);
        QVERIFY(bank2 != nullptr);
        QCOMPARE(bank2->spriteCount, 20);

        const VicRegisterCluster* const cl = find_cluster(analysis, 0x61A2U);
        QVERIFY(cl != nullptr);
        QCOMPARE(cl->d018, std::optional<uint8_t> { 0xBCU });
        QCOMPARE(cl->d021, std::optional<uint8_t> { 6U });
        QCOMPARE(analysis.pageMap[0xF8], MemoryRegionKind::kCharset);
    }

    // 5. super-mario-vice3.6.vsf (C64, Active $F800 MC, $C800 charset, $C900-$EF80 sprites, 0 clusters)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/super-mario-vice3.6.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0xF800U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0xF800U });
        QVERIFY(find_charset(analysis, 0xC800U) != nullptr);

        const SpriteBankDiscovery* const sp_mario = find_sprite_bank(analysis, 0xC900U, 0xEF80U);
        QVERIFY(sp_mario != nullptr);
        QCOMPARE(sp_mario->spriteCount, 154);

        QVERIFY(analysis.vicClusters.empty());
        QCOMPARE(analysis.pageMap[0xF8], MemoryRegionKind::kCharset);
    }

    // 6. the_race_128_vice3.vsf (C128, Active $3800 HR Bank 0 + Bank 1 analysis)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult bank0 = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!bank0.wasCanceled);
        QCOMPARE(bank0.ramBank, 0);
        QCOMPARE(bank0.activeVic.charsetAddress, uint16_t { 0x3800U });
        QVERIFY(!bank0.charsets.empty());
        QCOMPARE(bank0.charsets[0].address, uint16_t { 0x3800U });

        const SpriteBankDiscovery* const bank1 = find_sprite_bank(bank0, 0x6900U, 0x6E80U);
        QVERIFY(bank1 != nullptr);
        QCOMPARE(bank1->spriteCount, 22);
        const SpriteBankDiscovery* const bank2 = find_sprite_bank(bank0, 0x3000U, 0x3200U);
        QVERIFY(bank2 != nullptr);
        QCOMPARE(bank2->spriteCount, 8);

        int total_sprites_c128 = 0;
        for (const SpriteBankDiscovery& item : bank0.spriteBanks) {
            total_sprites_c128 += item.spriteCount;
        }
        QVERIFY2(total_sprites_c128 < 100, qPrintable(QStringLiteral("total_sprites_c128=%1").arg(total_sprites_c128)));

        // True C128MEM offset-11 addresses in Bank 0 ($2311 and $2BED).
        const VicRegisterCluster* const cl_sp = find_cluster(bank0, 0x2311U);
        QVERIFY(cl_sp != nullptr);
        QCOMPARE(cl_sp->d025, std::optional<uint8_t> { 1U });
        QCOMPARE(cl_sp->d026, std::optional<uint8_t> { 1U });

        const VicRegisterCluster* const cl_vic = find_cluster(bank0, 0x2BEDU);
        QVERIFY(cl_vic != nullptr);
        QCOMPARE(cl_vic->d018, std::optional<uint8_t> { 0x1EU });
        QCOMPARE(cl_vic->d021, std::optional<uint8_t> { 2U });
        QCOMPARE(bank0.pageMap[0x38], MemoryRegionKind::kCharset);

        // Bank 1 analysis runs cleanly without crashing and classifies non-empty pages.
        const ViceAnalysisResult bank1_res = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 1);
        QVERIFY(!bank1_res.wasCanceled);
        QCOMPARE(bank1_res.ramBank, 1);
        int non_empty_bank1_pages = 0;
        for (const MemoryRegionKind kind : bank1_res.pageMap) {
            if (kind != MemoryRegionKind::kEmpty) {
                ++non_empty_bank1_pages;
            }
        }
        QVERIFY(non_empty_bank1_pages > 0);
    }

    // 7. world_cup_carnival.vsf (C64, Active $3000 MC)
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/world_cup_carnival.vsf")));
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.errorMessage()));
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*loaded.value(), 0);
        QVERIFY(!analysis.wasCanceled);
        QCOMPARE(analysis.activeVic.charsetAddress, uint16_t { 0x3000U });
        QVERIFY(!analysis.charsets.empty());
        QCOMPARE(analysis.charsets[0].address, uint16_t { 0x3000U });
        QVERIFY(find_charset(analysis, 0x3800U) != nullptr);

        const SpriteBankDiscovery* const sp1 = find_sprite_bank(analysis, 0x26C0U, 0x3000U);
        QVERIFY(sp1 != nullptr);
        QCOMPARE(sp1->spriteCount, 37);
        const SpriteBankDiscovery* const sp2 = find_sprite_bank(analysis, 0x2000U, 0x2480U);
        QVERIFY(sp2 != nullptr);
        QCOMPARE(sp2->spriteCount, 18);

        const VicRegisterCluster* const cl_pal = find_cluster(analysis, 0x462FU);
        QVERIFY(cl_pal != nullptr);
        QCOMPARE(cl_pal->d021, std::optional<uint8_t> { 5U });
        QCOMPARE(cl_pal->d022, std::optional<uint8_t> { 9U });
        QCOMPARE(cl_pal->d023, std::optional<uint8_t> { 1U });

        const VicRegisterCluster* const cl_sp = find_cluster(analysis, 0x4C1BU);
        QVERIFY(cl_sp != nullptr);
        QVERIFY(cl_sp->d025.has_value());
        QVERIFY(cl_sp->d026.has_value());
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
        std::array<uint8_t, 1024> cram { };
        std::array<uint8_t, 64> vregs { };
        vregs[0x11U] = 0x1BU;
        vregs[0x16U] = 0x08U;
        vregs[0x18U] = 0x14U;
        const auto created = ViceSnapshot::fromRawMemory(
            std::move(banks),
            cram,
            vregs,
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
        const auto snap1 = make_synthetic_snapshot(*ram);
        QVERIFY(snap1 != nullptr);
        const ViceAnalysisResult res1 = vchar64::vice::AnalyzeViceSnapshot(*snap1, 0);
        QVERIFY(res1.vicClusters.empty());

        ram->fill(0U);
        (*ram)[0xFFFCU] = 0xA9U;
        (*ram)[0xFFFDU] = 0x05U;
        (*ram)[0xFFFEU] = 0x8DU;
        (*ram)[0xFFFFU] = 0x21U;
        const auto snap2 = make_synthetic_snapshot(*ram);
        QVERIFY(snap2 != nullptr);
        const ViceAnalysisResult res2 = vchar64::vice::AnalyzeViceSnapshot(*snap2, 0);
        QVERIFY(res2.vicClusters.empty());
    }

    // 2. 6502 register clobber, control-flow invalidation, independent register tracking, & $DD00 filtering.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);

        auto write_bytes = [&](size_t addr, std::initializer_list<uint8_t> bytes) {
            size_t cursor = addr;
            for (const uint8_t value : bytes) {
                (*ram)[cursor++] = value;
            }
        };

        // Block A ($1000): LDA #$05; RTS; STA $D021 + valid nearby $D022/$D023 -> $D021 must NOT be recorded!
        write_bytes(0x1000U, { 0xA9U, 0x05U, 0x60U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x03U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x04U, 0x8DU, 0x23U, 0xD0U });
        // Block B ($1100): LDA #$05; JSR $1000; STA $D021 -> must NOT record $D021
        write_bytes(0x1100U, { 0xA9U, 0x05U, 0x20U, 0x00U, 0x10U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x06U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x07U, 0x8DU, 0x23U, 0xD0U });
        // Block C ($1200): LDA #$05; JMP $2000; STA $D021 -> must NOT record $D021
        write_bytes(0x1200U, { 0xA9U, 0x05U, 0x4CU, 0x00U, 0x20U, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x08U, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x09U, 0x8DU, 0x23U, 0xD0U });
        // Block D ($1300): LDA #$05; LDA ($FB),Y; STA $D021 -> must NOT record $D021
        write_bytes(0x1300U, { 0xA9U, 0x05U, 0xB1U, 0xFBU, 0x8DU, 0x21U, 0xD0U, 0xA9U, 0x0AU, 0x8DU, 0x22U, 0xD0U, 0xA9U, 0x0BU, 0x8DU, 0x23U, 0xD0U });
        // Block E ($1400): LDA #$05; LDX #$02; STA $D021; STX $D022 -> MUST record BOTH $D021=5 and $D022=2!
        write_bytes(0x1400U, { 0xA9U, 0x05U, 0xA2U, 0x02U, 0x8DU, 0x21U, 0xD0U, 0x8EU, 0x22U, 0xD0U });
        // Block F ($1500): Standalone LDA #$03; STA $DD00; LDA #$02; STA $DD00 -> MUST be rejected (Kernal/IEC noise)!
        write_bytes(0x1500U, { 0xA9U, 0x03U, 0x8DU, 0x00U, 0xDDU, 0xA9U, 0x02U, 0x8DU, 0x00U, 0xDDU });

        const auto snap = make_synthetic_snapshot(*ram);
        QVERIFY(snap != nullptr);
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*snap, 0);

        bool found_independent_pair = false;
        for (const VicRegisterCluster& cl : analysis.vicClusters) {
            // Blocks A..D ($1000..$13FF): must never have $D021 recorded.
            if (cl.codeAddress >= 0x1000U && cl.codeAddress < 0x1400U) {
                QVERIFY2(!cl.d021.has_value(), qPrintable(QStringLiteral("Unexpected $D021 at $%1").arg(cl.codeAddress, 4, 16, QLatin1Char('0'))));
            }
            // Block E ($1404): exact independent register pair $D021=5 and $D022=2.
            if (cl.codeAddress == 0x1404U) {
                QCOMPARE(cl.d021, std::optional<uint8_t> { 5U });
                QCOMPARE(cl.d022, std::optional<uint8_t> { 2U });
                found_independent_pair = true;
            }
            // Block F ($1500..$15FF): standalone $DD00-only cluster must be absent.
            QVERIFY(cl.codeAddress < 0x1500U || cl.codeAddress >= 0x1600U);
        }
        QVERIFY(found_independent_pair);
    }

    // 3. 21x3 sprite detector false-positive rejection (uniform striped fills & 6502 LDA/STA code blocks).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);

        // 16 contiguous slots of striped fills (only 2 distinct 3-byte rows -> < 5 distinct rows).
        for (int slot = 0; slot < 16; ++slot) {
            const size_t base = 0x2000U + static_cast<size_t>(slot) * 64U;
            for (int row = 0; row < 21; ++row) {
                const uint8_t pat = ((row & 1) == 0) ? 0xAAU : 0x55U;
                (*ram)[base + static_cast<size_t>(row) * 3U] = pat;
                (*ram)[base + static_cast<size_t>(row) * 3U + 1U] = pat;
                (*ram)[base + static_cast<size_t>(row) * 3U + 2U] = pat;
            }
        }

        // 16 contiguous slots of 6502 LDA #imm; STA abs code with high stride-3 bit similarity.
        for (int slot = 0; slot < 16; ++slot) {
            const size_t base = 0x4000U + static_cast<size_t>(slot) * 64U;
            for (int row = 0; row < 21; ++row) {
                (*ram)[base + static_cast<size_t>(row) * 3U] = static_cast<uint8_t>(
                    0x10U + static_cast<unsigned int>(row));
                (*ram)[base + static_cast<size_t>(row) * 3U + 1U] = 0x00U;
                (*ram)[base + static_cast<size_t>(row) * 3U + 2U] = 0x00U;
            }
            (*ram)[base + 0U] = 0xA9U;
            (*ram)[base + 1U] = 0x01U;
            (*ram)[base + 2U] = 0x8DU;
            (*ram)[base + 3U] = 0x00U;
            (*ram)[base + 4U] = 0x04U;
        }

        const auto snap = make_synthetic_snapshot(*ram);
        QVERIFY(snap != nullptr);
        const ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(*snap, 0);
        QVERIFY(analysis.spriteBanks.empty());
    }

    // 4. Sparse map duplicate-half rejection (< 32 non-dominant pairs) vs positive >= 32 contrast.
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

        const auto snap = make_synthetic_snapshot(*ram);
        QVERIFY(snap != nullptr);
        const ViceMapScanResult scan = vchar64::vice::ScanViceMapDiscoveries(
            *snap,
            0,
            15,
            ViceMapLayout::kRowMajor);
        QVERIFY(!scan.wasCanceled);
        QVERIFY(!scan.mapDiscoveries.empty());
        bool found_sparse_6000 = false;
        for (const MapDiscovery& disc : scan.mapDiscoveries) {
            if (disc.address == 0x6000U && disc.width == 16 && disc.height == 64) {
                found_sparse_6000 = true;
                QVERIFY(!disc.isDuplicateHalf);
                QVERIFY(!disc.suggestedUniqueCrop.has_value());
                QCOMPARE(disc.nonDominantPairs, 25);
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
        const auto snap_dup = make_synthetic_snapshot(*ram);
        QVERIFY(snap_dup != nullptr);

        const ViceMapScanResult scan_rm = vchar64::vice::ScanViceMapDiscoveries(
            *snap_dup,
            0,
            15,
            ViceMapLayout::kRowMajor);
        bool found_dup_rm = false;
        for (const MapDiscovery& disc : scan_rm.mapDiscoveries) {
            if (disc.address == 0x6000U && disc.width == 16 && disc.height == 64) {
                found_dup_rm = true;
                QVERIFY(disc.isDuplicateHalf);
                QCOMPARE(disc.nonDominantPairs, 35);
                QCOMPARE(disc.nonDominantMatch, 1.0);
                QCOMPARE(disc.suggestedUniqueCrop, std::optional<QRect> { QRect(0, 0, 16, 32) });
            }
        }
        QVERIFY(found_dup_rm);

        const ViceMapScanResult scan_flipy = vchar64::vice::ScanViceMapDiscoveries(
            *snap_dup,
            0,
            15,
            ViceMapLayout::kRowMajorFlipY);
        bool found_dup_flipy = false;
        for (const MapDiscovery& disc : scan_flipy.mapDiscoveries) {
            if (disc.address == 0x6000U && disc.width == 16 && disc.height == 64) {
                found_dup_flipy = true;
                QVERIFY(disc.isDuplicateHalf);
                QCOMPARE(disc.nonDominantPairs, 35);
                QCOMPARE(disc.suggestedUniqueCrop, std::optional<QRect> { QRect(0, 32, 16, 32) });
            }
        }
        QVERIFY(found_dup_flipy);
    }

    // 5. Cooperative cancellation across AnalyzeViceSnapshot(), ScanViceMapDiscoveries(), and ScanViceMapCandidates().
    {
        const auto loaded = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo.vsf")));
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
    using vchar64::vice::ViceSpriteRipMode;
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
        QVERIFY2(actual.spriteBank() == expected.spriteBank(), label);
        QVERIFY2(actual.entityTypes() == expected.entityTypes(), label);
        QVERIFY2(actual.entityLayers() == expected.entityLayers(), label);
    };

    const auto rambo_res = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/rambo.vsf")));
    QVERIFY(rambo_res.isOk());
    const std::shared_ptr<const ViceSnapshot> rambo_snap = rambo_res.value();

    // 1. Zero-tile-rasterization map scrub (lastSyncedTileCount() == 0).
    ViceRipSession session;
    session.setSnapshot(rambo_snap);

    ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = 0xD000U;
    cfg.screenRamAddress = rambo_snap->info().detectedScreenRamAddress;
    cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
    cfg.useTileTable = true;
    cfg.tileTableAddress = 0xEF00U;
    cfg.tileSize = QSize(8, 8);
    cfg.tileCount = 68;
    cfg.tileLayout = ViceTileLayout::kInterleavedRowMajorFlipY;
    cfg.mapRamAddress = 0xE000;
    cfg.mapSize = QSize(16, 238);
    cfg.mapLayout = ViceMapLayout::kRowMajor;
    cfg.spriteMode = ViceSpriteRipMode::kRamBank;
    cfg.spriteBankAddress = 0x5440U;
    cfg.spriteCount = 16;
    session.setConfig(cfg);

    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kAll));
    QVERIFY(session.previewState() != nullptr);
    QCOMPARE(session.previewState()->undoStack()->count(), 0);

    // Warm TileAtlasCache once.
    session.tileAtlasCache().sync(*session.previewState());
    QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

    // Mutate mapRamAddress ($E000 -> $E100), mapLayout (kRowMajor -> kRowMajorFlipY),
    // and map16BitLE (false -> true -> false): ONLY kMap executes, 0 tiles rasterized!
    cfg.mapRamAddress = 0xE100;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.mapLayout = ViceMapLayout::kRowMajorFlipY;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.map16BitLE = true;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.map16BitLE = false;
    cfg.mapRamAddress = 0xE000;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // Mutate mapSize (16x238 -> 16x119): kMap | kSprites, still 0 tiles rasterized!
    cfg.mapSize = QSize(16, 119);
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // 2. mapCropRect zero-rip invariant (set, resize, clear).
    cfg.mapCropRect = QRect(1, 2, 10, 20);
    session.setConfig(cfg);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.mapCropRect = QRect(2, 3, 8, 12);
    session.setConfig(cfg);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));

    cfg.mapCropRect.reset();
    session.setConfig(cfg);
    QVERIFY(!session.hasPendingDirtyStages());
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kNone));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // 3. Materials-only and Sprites-only cache isolation (lastSyncedTileCount() == 0).
    cfg.charMaterialsRamAddress = 0x3800;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMaterials));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.charMaterialsHighNibble = true;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMaterials));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.spriteBankAddress = 0x5800U;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.spriteCount = 32;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.spriteBankMulticolor = true;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.autoPairSpriteOverlays = false;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    cfg.placeActiveSpritesAsEntities = true;
    session.setConfig(cfg);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    VicePaletteOverrides pal_overrides;
    pal_overrides.spriteMulticolors = std::array<uint8_t, 2> { 3U, 7U };
    session.setPaletteOverrides(pal_overrides);
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    session.setSpriteSelectionMask(std::vector<bool> { true, false });
    QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kSprites));
    session.tileAtlasCache().sync(*session.previewState());
    QCOMPARE(session.tileAtlasCache().lastSyncedTileCount(), 0);

    // 4. Mandatory markAllDirty() invalidation on in-place edits (TileAtlasCache landmine).
    {
        const QImage atlas_before_cs = session.tileAtlasCache().atlasImage().copy();
        cfg.charsetOrBitmapAddress = 0x7800U;
        session.setConfig(cfg);
        const uint32_t cs_stages = session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(cs_stages, RipDirtyStage::kCharset));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        QVERIFY(session.tileAtlasCache().atlasImage() != atlas_before_cs);

        // Restore $D000 and scrub tileTableAddress ($EF00 -> $EE00) keeping tileSize & tileCount identical.
        cfg.charsetOrBitmapAddress = 0xD000U;
        session.setConfig(cfg);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());
        const QImage atlas_before_tl = session.tileAtlasCache().atlasImage().copy();
        const uint64_t rev_before = session.previewState()->tileTableRevision();

        cfg.tileTableAddress = 0xEE00U;
        session.setConfig(cfg);
        const uint32_t tl_stages = session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(tl_stages, RipDirtyStage::kTileset));
        QVERIFY(session.previewState()->tileTableRevision() > rev_before);
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        QVERIFY(session.tileAtlasCache().atlasImage() != atlas_before_tl);

        // Restore $EF00; mutate vicBgColors, globalForeground, foregroundColorMode -> kPalette + cache invalidated.
        cfg.tileTableAddress = 0xEF00U;
        session.setConfig(cfg);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());

        pal_overrides.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 6U };
        session.setPaletteOverrides(pal_overrides);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        // Changing $D021 while in kRamBank mode must mark BOTH kPalette | kSprites
        // (because kRamBank sprite default contrast color avoids $D021).
        cfg.spriteMode = ViceSpriteRipMode::kRamBank;
        session.setConfig(cfg);
        static_cast<void>(session.syncDirtyStages());
        pal_overrides.vicBgColors = std::array<uint8_t, 4> { 1U, 0U, 8U, 6U };
        session.setPaletteOverrides(pal_overrides);
        QCOMPARE(
            session.syncDirtyStages(),
            StageMask(RipDirtyStage::kPalette) | StageMask(RipDirtyStage::kSprites));
        pal_overrides.vicBgColors = std::array<uint8_t, 4> { 11U, 0U, 8U, 6U };
        session.setPaletteOverrides(pal_overrides);
        static_cast<void>(session.syncDirtyStages());
        cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        session.setConfig(cfg);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());

        // Custom colorRamAddress in Text mode marks kMap | kPalette and invalidates atlas.
        cfg.colorRamAddress = 0xD800;
        session.setConfig(cfg);
        QCOMPARE(
            session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);
        cfg.colorRamAddress = -1;
        session.setConfig(cfg);
        static_cast<void>(session.syncDirtyStages());
        session.tileAtlasCache().sync(*session.previewState());

        pal_overrides.globalForeground = 14U;
        session.setPaletteOverrides(pal_overrides);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        // PER_TILE with tileOrCharColorRamAddress < 0: changing mapRamAddress runs kMap | kPalette and invalidates atlas!
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        cfg.tileOrCharColorRamAddress = -1;
        session.setConfig(cfg);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());

        cfg.mapRamAddress = 0xE200;
        session.setConfig(cfg);
        QCOMPARE(session.syncDirtyStages(), StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        session.tileAtlasCache().sync(*session.previewState());
        QVERIFY(session.tileAtlasCache().lastSyncedTileCount() > 0);

        ViceRipSession cold_per_tile;
        cold_per_tile.setSnapshot(rambo_snap);
        cold_per_tile.setPaletteOverrides(pal_overrides);
        cold_per_tile.setConfig(cfg);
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
        std::array<uint8_t, 1024> cram { };
        cram.fill(0x03U);
        (*ram)[0x0400] = 0x01U;
        cram[0] = 0x0AU;
        (*ram)[0x0401] = 0x02U;
        cram[1] = 0x0CU;
        std::array<uint8_t, 64> vregs { };
        vregs[0x11] = 0x1BU;
        vregs[0x16] = 0x08U;
        vregs[0x18] = 0x14U;

        const auto snap_res = ViceSnapshot::fromRawMemory({ *ram }, cram, vregs, 0x03U, false, QStringLiteral("StaleColors"));
        QVERIFY(snap_res.isOk());

        // 5a. FOREGROUND_COLOR_PER_CHAR_DEF: 0xD800 -> -1 must clear stale _charColors!
        ViceRipSession char_session;
        char_session.setSnapshot(snap_res.value());
        ViceRipConfig ccfg;
        ccfg.screenRamAddress = 0x0400U;
        ccfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF);
        ccfg.tileOrCharColorRamAddress = 0xD800;
        char_session.setConfig(ccfg);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->charColors()[0], uint8_t { 5U });

        ccfg.tileOrCharColorRamAddress = -1;
        char_session.setConfig(ccfg);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->charColors()[0], State::TILE_COLORS_DEFAULT);

        ViceRipSession cold_char;
        cold_char.setSnapshot(snap_res.value());
        cold_char.setConfig(ccfg);
        static_cast<void>(cold_char.syncDirtyStages());
        assert_states_equivalent(*char_session.previewState(), *cold_char.previewState(), "PER_CHAR_DEF clear");

        // 5b. FOREGROUND_COLOR_PER_TILE: 0xD800 -> -1 must reset _tileColors before reverse-scanning map + colorMap!
        ccfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        ccfg.tileOrCharColorRamAddress = 0xD800;
        char_session.setConfig(ccfg);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->tileColors()[50], uint8_t { (50 + 5) & 0x0F });

        ccfg.tileOrCharColorRamAddress = -1;
        char_session.setConfig(ccfg);
        static_cast<void>(char_session.syncDirtyStages());
        QCOMPARE(char_session.previewState()->tileColors()[1], uint8_t { 0x0AU });
        QCOMPARE(char_session.previewState()->tileColors()[2], uint8_t { 0x0CU });
        QCOMPARE(char_session.previewState()->tileColors()[50], State::TILE_COLORS_DEFAULT);

        ViceRipSession cold_tile;
        cold_tile.setSnapshot(snap_res.value());
        cold_tile.setConfig(ccfg);
        static_cast<void>(cold_tile.syncDirtyStages());
        assert_states_equivalent(*char_session.previewState(), *cold_tile.previewState(), "PER_TILE clear");
    }

    // 6. Bitmap mode transitions & screenRamAddress.
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        for (int i = 0; i < 1000; ++i) {
            (*ram)[static_cast<size_t>(0x0400 + i)] = 0x72U; // Hi-Res fg = 7, bg = 2
            (*ram)[static_cast<size_t>(0x0800 + i)] = 0xE5U; // Second screen RAM: fg = 14, bg = 5
            (*ram)[static_cast<size_t>(0x2000 + i * 8)] = static_cast<uint8_t>(i & 0xFF);
        }
        std::array<uint8_t, 1024> cram { };
        cram.fill(0x09U); // Multicolor D800 = 9
        std::array<uint8_t, 64> vregs { };
        vregs[0x11] = 0x3BU;
        vregs[0x16] = 0x08U;
        vregs[0x18] = 0x18U;

        const auto snap_res = ViceSnapshot::fromRawMemory({ *ram }, cram, vregs, 0x03U, false, QStringLiteral("BitmapTransitions"));
        QVERIFY(snap_res.isOk());

        ViceRipSession bmp_session;
        bmp_session.setSnapshot(snap_res.value());
        ViceRipConfig bcfg;
        bcfg.charsetOrBitmapAddress = 0x2000U;
        bcfg.screenRamAddress = 0x0400U;
        bcfg.pictureRipMode = false;
        bcfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        bmp_session.setConfig(bcfg);
        static_cast<void>(bmp_session.syncDirtyStages());
        bmp_session.tileAtlasCache().sync(*bmp_session.previewState());

        // Text -> Bitmap Hi-Res triggers kAll and invalidates TileAtlasCache.
        bcfg.pictureRipMode = true;
        bcfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        bmp_session.setConfig(bcfg);
        QCOMPARE(bmp_session.syncDirtyStages(), StageMask(RipDirtyStage::kAll));
        bmp_session.tileAtlasCache().sync(*bmp_session.previewState());
        QVERIFY(bmp_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bmp_session.previewState()->tileColors()[0], uint8_t { 7U });
        QCOMPARE(bmp_session.previewState()->colorMap()[0], uint8_t { 7U });
        QCOMPARE(bmp_session.previewState()->tileScreenColors()[0], uint8_t { 0x72U });

        // Bitmap Hi-Res -> Bitmap Multicolor switches _tileColors & _colorMaps[0] from (screen>>4) to $D800.
        bcfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        bmp_session.setConfig(bcfg);
        const uint32_t bmp_switch = bmp_session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(bmp_switch, RipDirtyStage::kCharset));
        QVERIFY(vchar64::vice::HasDirtyStage(bmp_switch, RipDirtyStage::kMap));
        QVERIFY(vchar64::vice::HasDirtyStage(bmp_switch, RipDirtyStage::kPalette));
        bmp_session.tileAtlasCache().sync(*bmp_session.previewState());
        QVERIFY(bmp_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bmp_session.previewState()->tileColors()[0], uint8_t { 9U });
        QCOMPARE(bmp_session.previewState()->colorMap()[0], uint8_t { 9U });

        // screenRamAddress change in Bitmap Multicolor runs kMap | kPalette | kSprites & updates screen colors.
        bcfg.screenRamAddress = 0x0800U;
        bmp_session.setConfig(bcfg);
        QCOMPARE(
            bmp_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette) | StageMask(RipDirtyStage::kSprites));
        bmp_session.tileAtlasCache().sync(*bmp_session.previewState());
        QVERIFY(bmp_session.tileAtlasCache().lastSyncedTileCount() > 0);
        QCOMPARE(bmp_session.previewState()->tileScreenColors()[0], uint8_t { 0xE5U });
        QCOMPARE((*bmp_session.previewState()->screenColorMapAt(0))[0], uint8_t { 0xE5U });

        // Switch back to Bitmap Hi-Res and scrub screenRamAddress -> updates Hi-Res _tileColors & _colorMaps[0].
        bcfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        bmp_session.setConfig(bcfg);
        static_cast<void>(bmp_session.syncDirtyStages());
        QCOMPARE(bmp_session.previewState()->tileColors()[0], uint8_t { 0x0EU });
        QCOMPARE(bmp_session.previewState()->colorMap()[0], uint8_t { 0x0EU });

        bcfg.screenRamAddress = 0x0400U;
        bmp_session.setConfig(bcfg);
        QCOMPARE(
            bmp_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette) | StageMask(RipDirtyStage::kSprites));
        QCOMPARE(bmp_session.previewState()->tileColors()[0], uint8_t { 7U });
        QCOMPARE(bmp_session.previewState()->colorMap()[0], uint8_t { 7U });

        // colorRamAddress change in Bitmap mode marks kCharset | kMap | kPalette.
        bcfg.colorRamAddress = 0xD800;
        bmp_session.setConfig(bcfg);
        QCOMPARE(
            bmp_session.syncDirtyStages(),
            StageMask(RipDirtyStage::kCharset) | StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette));
        bcfg.colorRamAddress = -1;
        bmp_session.setConfig(bcfg);
        static_cast<void>(bmp_session.syncDirtyStages());

        ViceRipSession cold_bmp;
        cold_bmp.setSnapshot(snap_res.value());
        cold_bmp.setConfig(bcfg);
        static_cast<void>(cold_bmp.syncDirtyStages());
        assert_states_equivalent(*bmp_session.previewState(), *cold_bmp.previewState(), "Bitmap Hi-Res screen scrub");
    }

    // 7. Switching useTileTable true -> false (with active entities).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);
        (*ram)[0x0400] = 200U; // Cell >= 68 in formulaic mode, clamped to 0 when tileCount=68
        (*ram)[0x07F8] = 0x80U; // Sprite 0 pointer -> $2000
        (*ram)[0x2000] = 0xFFU;
        std::array<uint8_t, 1024> cram { };
        cram.fill(0x01U);
        std::array<uint8_t, 64> vregs { };
        vregs[0x15] = 0x01U; // Sprite 0 enabled
        vregs[0x00] = 100U; // vicX = 100 -> shifted = 88 -> 8x8 tile pitch (64 px) => x=1, 1x1 pitch (8 px) => x=11
        vregs[0x01] = 120U; // vicY = 120 -> shifted = 80 -> 8x8 pitch => y=1, 1x1 pitch => y=10

        const auto snap_res = ViceSnapshot::fromRawMemory({ *ram }, cram, vregs, 0x03U, false, QStringLiteral("TileToggle"));
        QVERIFY(snap_res.isOk());

        ViceRipSession tt_session;
        tt_session.setSnapshot(snap_res.value());
        ViceRipConfig tcfg;
        tcfg.screenRamAddress = 0x0400U;
        tcfg.useTileTable = true;
        tcfg.tileTableAddress = 0x3000U;
        tcfg.tileSize = QSize(8, 8);
        tcfg.tileCount = 68;
        tcfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        tcfg.placeActiveSpritesAsEntities = true;
        tt_session.setConfig(tcfg);
        static_cast<void>(tt_session.syncDirtyStages());
        tt_session.tileAtlasCache().sync(*tt_session.previewState());
        QCOMPARE(tt_session.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(tt_session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 0);
        QCOMPARE(tt_session.previewState()->entityLayer(0).entities.size(), size_t { 1U });
        QCOMPARE(tt_session.previewState()->entityLayer(0).entities[0].x, uint16_t { 1U });
        QCOMPARE(tt_session.previewState()->entityLayer(0).entities[0].y, uint16_t { 1U });

        tcfg.useTileTable = false;
        tt_session.setConfig(tcfg);
        const uint32_t executed = tt_session.syncDirtyStages();
        QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kTileset));
        QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kMap));
        QVERIFY(vchar64::vice::HasDirtyStage(executed, RipDirtyStage::kSprites));
        tt_session.tileAtlasCache().sync(*tt_session.previewState());
        QVERIFY(tt_session.tileAtlasCache().lastSyncedTileCount() > 0);

        QCOMPARE(tt_session.previewState()->getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(tt_session.previewState()->getTileProperties().size, QSize(1, 1));
        QCOMPARE(tt_session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 200);
        QCOMPARE(tt_session.previewState()->entityLayer(0).entities[0].x, uint16_t { 11U });
        QCOMPARE(tt_session.previewState()->entityLayer(0).entities[0].y, uint16_t { 10U });
    }

    // 8 & 10. Zero-undo-stack leak stress test (50 mutations across C128 banks, Bitmap, tiles, materials, maps)
    //         AND Incremental vs Cold Full-Rip Equivalence Oracle!
    {
        const auto c128_res = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf")));
        QVERIFY(c128_res.isOk());
        const std::shared_ptr<const ViceSnapshot> c128_snap = c128_res.value();

        ViceRipSession stress;
        stress.setSnapshot(c128_snap);
        ViceRipConfig scfg = ViceRipSession::makeDefaultConfig(*c128_snap);
        VicePaletteOverrides spal;
        stress.setConfig(scfg);
        static_cast<void>(stress.syncDirtyStages());
        QCOMPARE(stress.previewState()->undoStack()->count(), 0);

        for (int step = 0; step < 50; ++step) {
            switch (step % 10) {
            case 0:
                scfg.charsetOrBitmapAddress = static_cast<uint16_t>(
                    (static_cast<unsigned int>(step / 10) * 0x0800U) & 0xF800U);
                break;
            case 1:
                scfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
                break;
            case 2:
                scfg.useTileTable = true;
                scfg.tileTableAddress = 0x2000U;
                scfg.tileSize = QSize(2, 2);
                scfg.tileCount = 32;
                scfg.charMaterialsRamAddress = 0x3000;
                break;
            case 3:
                scfg.mapRamAddress = 0x4000;
                scfg.mapSize = QSize(20, 16);
                scfg.mapLayout = ViceMapLayout::kRowMajorFlipY;
                break;
            case 4:
                scfg.mapCropRect = QRect(1, 1, 10, 8);
                break;
            case 5:
                scfg.ramBank = 1;
                break;
            case 6:
                scfg.pictureRipMode = true;
                scfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
                break;
            case 7:
                scfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
                break;
            case 8:
                scfg.pictureRipMode = false;
                scfg.ramBank = 0;
                scfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
                scfg.useTileTable = false;
                scfg.mapRamAddress = -1;
                scfg.mapSize = QSize(40, 25);
                scfg.charMaterialsRamAddress = -1;
                break;
            case 9:
                spal.vicBgColors = std::array<uint8_t, 4> {
                    static_cast<uint8_t>(step & 0x0F),
                    2U,
                    4U,
                    6U,
                };
                spal.globalForeground = static_cast<uint8_t>((step + 3) & 0x0F);
                stress.setPaletteOverrides(spal);
                break;
            default:
                break;
            }
            stress.setConfig(scfg);
            static_cast<void>(stress.syncDirtyStages());
            QCOMPARE(stress.previewState()->undoStack()->count(), 0);
        }

        // Differential Oracle: final incremental state must match a brand-new cold session byte-for-byte.
        ViceRipSession cold_oracle;
        cold_oracle.setSnapshot(c128_snap);
        cold_oracle.setPaletteOverrides(spal);
        cold_oracle.setConfig(stress.config());
        static_cast<void>(cold_oracle.syncDirtyStages());
        assert_states_equivalent(*stress.previewState(), *cold_oracle.previewState(), "50-step differential oracle");
    }

    // 9. Preview entity gating: disable -> scrub charset & map -> stays cleared -> re-enable -> restores without re-rip.
    {
        const auto bm_res = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/bluemax.vsf")));
        QVERIFY(bm_res.isOk());

        ViceRipSession ent_session;
        ent_session.setSnapshot(bm_res.value());
        ViceRipConfig ecfg = ViceRipSession::makeDefaultConfig(*bm_res.value());
        ecfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        ecfg.placeActiveSpritesAsEntities = true;
        ent_session.setConfig(ecfg);
        static_cast<void>(ent_session.syncDirtyStages());
        QVERIFY(!ent_session.previewState()->entityTypes().empty());
        QVERIFY(!ent_session.previewState()->entityLayer(0).entities.empty());
        const size_t initial_entity_count = ent_session.previewState()->entityLayer(0).entities.size();

        // Disable preview entities -> clears immediately without marking dirty stages.
        ent_session.setPreviewEntitiesEnabled(false);
        QVERIFY(!ent_session.hasPendingDirtyStages());
        QVERIFY(ent_session.previewState()->entityTypes().empty());
        QVERIFY(ent_session.previewState()->entityLayer(0).entities.empty());

        // Scrub charset & map -> preview entities MUST remain cleared!
        ecfg.charsetOrBitmapAddress = 0x3000U;
        ecfg.mapRamAddress = 0x0800;
        ent_session.setConfig(ecfg);
        static_cast<void>(ent_session.syncDirtyStages());
        QVERIFY(ent_session.previewState()->entityTypes().empty());
        QVERIFY(ent_session.previewState()->entityLayer(0).entities.empty());

        // Re-enable -> restores immediately without RAM re-rip!
        ent_session.setPreviewEntitiesEnabled(true);
        QVERIFY(!ent_session.hasPendingDirtyStages());
        QCOMPARE(ent_session.previewState()->entityLayer(0).entities.size(), initial_entity_count);
    }

    // 11. Sprite selection mask preservation across unrelated edits vs automatic reset on sprite source change.
    {
        const auto c128_res = ViceSnapshot::loadFromFile(SourcePath(QStringLiteral("tests/the_race_128_vice3.vsf")));
        QVERIFY(c128_res.isOk());
        const std::shared_ptr<const ViceSnapshot> c128_snap = c128_res.value();

        ViceRipSession mask_session;
        mask_session.setSnapshot(c128_snap);
        ViceRipConfig mcfg;
        mcfg.ramBank = 0;
        mcfg.charsetOrBitmapAddress = 0x3800U;
        mcfg.screenRamAddress = 0x0400U;
        mcfg.spriteMode = ViceSpriteRipMode::kRamBank;
        mcfg.spriteBankAddress = 0x6900U;
        mcfg.spriteCount = 4;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), (std::vector<bool> { true, true, true, true }));

        // Explicit cherry-pick mask { true, false, true, false }.
        const std::vector<bool> cherry_mask { true, false, true, false };
        mask_session.setSpriteSelectionMask(cherry_mask);
        static_cast<void>(mask_session.syncDirtyStages());

        // Unrelated edits (charset, screenRamAddress in kRamBank mode, spriteBankMulticolor, $D025/$D026, crop)
        // MUST preserve the user's explicit cherry-pick mask!
        mcfg.charsetOrBitmapAddress = 0x3000U;
        mcfg.screenRamAddress = 0x0800U;
        mcfg.spriteBankMulticolor = true;
        mcfg.mapCropRect = QRect(0, 0, 10, 10);
        mask_session.setConfig(mcfg);
        VicePaletteOverrides mpal;
        mpal.spriteMulticolors = std::array<uint8_t, 2> { 4U, 5U };
        mask_session.setPaletteOverrides(mpal);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), cherry_mask);

        vchar64::ViceMergeSelection sp_sel;
        sp_sel.importSprites = true;
        const auto new_proj = mask_session.buildFinalizedNewProjectState(sp_sel);
        QVERIFY(new_proj.isOk());
        QCOMPARE(new_proj.value()->spriteBank().sprites.size(), size_t { 2U });
        const vchar64::ViceMergePayload merge_payload = mask_session.buildFinalizedMergePayload(sp_sel);
        QCOMPARE(merge_payload.sprites.sprites.size(), size_t { 2U });

        // Changing spriteCount (4 -> 16) resets the stale 4-slot mask to 16x true so sprites #4..#15 are NOT dropped!
        mcfg.spriteCount = 16;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask().size(), size_t { 16U });
        QCOMPARE(mask_session.buildFinalizedMergePayload(sp_sel).sprites.sprites.size(), size_t { 16U });

        // Changing spriteBankAddress resets an explicit mask to all-true for the new bank.
        mask_session.setSpriteSelectionMask(std::vector<bool> { true, false });
        mcfg.spriteBankAddress = 0x3000U;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), std::vector<bool>(16U, true));
        QCOMPARE(mask_session.buildFinalizedMergePayload(sp_sel).sprites.sprites.size(), size_t { 16U });

        // Changing spriteMode (kRamBank -> kActiveVicSprites -> kRamBank with 22 sprites) resets cleanly.
        mask_session.setSpriteSelectionMask(std::vector<bool> { true, false });
        mcfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask().size(), mask_session.rippedSprites().sprites.size());

        mask_session.setSpriteSelectionMask(std::vector<bool> { false });
        mcfg.spriteMode = ViceSpriteRipMode::kRamBank;
        mcfg.spriteBankAddress = 0x6900U;
        mcfg.spriteCount = 22;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), std::vector<bool>(22U, true));
        QCOMPARE(mask_session.buildFinalizedMergePayload(sp_sel).sprites.sprites.size(), size_t { 22U });

        // Changing ramBank (early kAll path) also resets explicit cherry-pick mask to all-true.
        mask_session.setSpriteSelectionMask(std::vector<bool> { true, false, false });
        mcfg.ramBank = 1;
        mask_session.setConfig(mcfg);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), std::vector<bool>(22U, true));
        QCOMPARE(mask_session.buildFinalizedMergePayload(sp_sel).sprites.sprites.size(), size_t { 22U });

        // Setting an explicit mask AFTER setConfig() (before syncDirtyStages()) is honored!
        mcfg.spriteCount = 6;
        mask_session.setConfig(mcfg);
        const std::vector<bool> post_cfg_mask { false, true, false, true, false, true };
        mask_session.setSpriteSelectionMask(post_cfg_mask);
        static_cast<void>(mask_session.syncDirtyStages());
        QCOMPARE(mask_session.spriteSelectionMask(), post_cfg_mask);
        QCOMPARE(mask_session.buildFinalizedMergePayload(sp_sel).sprites.sprites.size(), size_t { 3U });
    }
}

void TestViceStudio::testViceRipSessionMapCropFinalizationAndEntities()
{
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceSpriteRipMode;

    // Build a deterministic 2-bank C128 snapshot with distinct 40x25 map + color RAM cells
    // and 3 active VIC-II sprites projecting to:
    //   hw 0 -> tile (7, 6)  [INSIDE crop QRect(5, 4, 12, 10) -> shifted (2, 2)]
    //   hw 1 -> tile (1, 1)  [OUTSIDE crop]
    //   hw 2 -> tile (30, 20) [OUTSIDE crop]
    auto bank0 = std::make_unique<std::array<uint8_t, 65536>>();
    auto bank1 = std::make_unique<std::array<uint8_t, 65536>>();
    bank0->fill(0U);
    bank1->fill(0U);

    // Distinct charset bytes at $2000 so wantCharset = false fallback is distinguishable.
    for (size_t i = 0U; i < State::CHAR_BUFFER_SIZE; ++i) {
        (*bank0)[0x2000U + i] = static_cast<uint8_t>((i ^ 0xA5U) & 0xFFU);
    }

    std::array<uint8_t, 1024> cram { };
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t cell = static_cast<size_t>(y * 40 + x);
            (*bank0)[0x0400U + cell] = static_cast<uint8_t>((y * 7 + x * 3 + 1) & 0xFF);
            cram[cell] = static_cast<uint8_t>((x + y + 1) & 0x0F);
        }
    }

    // Active sprites 0, 1, 2 pointers at $07F8..$07FA -> $3000, $3040, $3080.
    (*bank0)[0x07F8U] = 0xC0U;
    (*bank0)[0x07F9U] = 0xC1U;
    (*bank0)[0x07FAU] = 0xC2U;
    (*bank0)[0x3000U] = 0xFFU;
    (*bank0)[0x3040U] = 0xAAU;
    (*bank0)[0x3080U] = 0x55U;

    std::array<uint8_t, 64> vregs { };
    vregs[0x11U] = 0x1BU;
    vregs[0x16U] = 0x08U;
    vregs[0x18U] = 0x18U;
    vregs[0x15U] = 0x07U; // Enable sprites 0, 1, 2
    // ProjectVicCoordToCell(vicX, 24, 12, 8, 40) = (vicX - 12) / 8
    // ProjectVicCoordToCell(vicY, 50, 10, 8, 25) = (vicY - 40) / 8
    // hw 0 -> (7, 6): vicX = 7*8 + 12 = 68, vicY = 6*8 + 40 = 88
    vregs[0x00U] = 68U;
    vregs[0x01U] = 88U;
    // hw 1 -> (1, 1): vicX = 1*8 + 12 = 20, vicY = 1*8 + 40 = 48
    vregs[0x02U] = 20U;
    vregs[0x03U] = 48U;
    // hw 2 -> (30, 20): vicX = 30*8 + 12 = 252, vicY = 20*8 + 40 = 200
    vregs[0x04U] = 252U;
    vregs[0x05U] = 200U;

    const auto snap_res = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *bank0, *bank1 },
        cram,
        vregs,
        0x03U,
        true,
        QStringLiteral("CropTestSnap"));
    QVERIFY(snap_res.isOk());
    const std::shared_ptr<const ViceSnapshot> snap = snap_res.value();

    // 1. Auto-clear invariant on mapSize, mapRamAddress, mapLayout, ramBank, pictureRipMode.
    {
        ViceRipSession auto_session;
        auto_session.setSnapshot(snap);
        ViceRipConfig base_cfg;
        base_cfg.charsetOrBitmapAddress = 0x2000U;
        base_cfg.screenRamAddress = 0x0400U;
        base_cfg.mapSize = QSize(40, 25);
        auto_session.setConfig(base_cfg);
        static_cast<void>(auto_session.syncDirtyStages());

        auto verify_auto_clear = [&](auto mutator, const char* field_name) {
            ViceRipConfig c = auto_session.config();
            c.mapCropRect = QRect(2, 3, 8, 8);
            auto_session.setConfig(c);
            QVERIFY2(auto_session.config().mapCropRect == QRect(2, 3, 8, 8), field_name);

            ViceRipConfig mutated = auto_session.config();
            mutator(mutated);
            auto_session.setConfig(mutated);
            QVERIFY2(!auto_session.config().mapCropRect.has_value(), field_name);
        };

        verify_auto_clear([](ViceRipConfig& c) { c.mapSize = QSize(20, 15); }, "mapSize");
        verify_auto_clear([](ViceRipConfig& c) { c.mapRamAddress = 0x0800; }, "mapRamAddress");
        verify_auto_clear([](ViceRipConfig& c) { c.mapLayout = ViceMapLayout::kRowMajorFlipY; }, "mapLayout");
        verify_auto_clear([](ViceRipConfig& c) { c.ramBank = 1; }, "ramBank");
        verify_auto_clear([](ViceRipConfig& c) { c.pictureRipMode = true; }, "pictureRipMode");
    }

    // 2. Normalization & clamping (inverted, partially OOB, empty, full-map).
    {
        ViceRipSession norm_session;
        norm_session.setSnapshot(snap);
        ViceRipConfig cfg;
        cfg.charsetOrBitmapAddress = 0x2000U;
        cfg.screenRamAddress = 0x0400U;
        cfg.mapSize = QSize(40, 25);
        norm_session.setConfig(cfg);
        static_cast<void>(norm_session.syncDirtyStages());

        cfg.mapCropRect = QRect(10, 10, -4, -4);
        norm_session.setConfig(cfg);
        const std::optional<QRect> inverted = norm_session.effectiveMapCropRect();
        QVERIFY(inverted.has_value());
        QVERIFY(inverted->width() > 0 && inverted->height() > 0);
        QVERIFY(QRect(0, 0, 40, 25).contains(*inverted));

        cfg.mapCropRect = QRect(-2, -2, 10, 10);
        norm_session.setConfig(cfg);
        QCOMPARE(norm_session.effectiveMapCropRect(), std::optional<QRect> { QRect(0, 0, 8, 8) });

        cfg.mapCropRect = QRect(0, 0, 0, 0);
        norm_session.setConfig(cfg);
        QVERIFY(!norm_session.effectiveMapCropRect().has_value());

        cfg.mapCropRect = QRect(0, 0, 40, 25);
        norm_session.setConfig(cfg);
        QVERIFY(!norm_session.effectiveMapCropRect().has_value());
    }

    // 3. Cropped buildFinalizedNewProjectState() & selective-import parity.
    ViceRipSession session;
    session.setSnapshot(snap);
    ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = 0x2000U;
    cfg.screenRamAddress = 0x0400U;
    cfg.mapSize = QSize(40, 25);
    cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
    cfg.placeActiveSpritesAsEntities = true;
    cfg.mapCropRect = QRect(5, 4, 12, 10);
    session.setConfig(cfg);
    static_cast<void>(session.syncDirtyStages());

    // Confirm preview state remains non-destructively uncropped (40x25 with all 3 entities).
    QCOMPARE(session.previewState()->getMapSize(), QSize(40, 25));
    QCOMPARE(session.previewState()->entityLayer(0).entities.size(), size_t { 3U });

    {
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importMap = true;
        sel.importVicColors = true;
        sel.importSprites = true;
        sel.importEntities = true;

        const auto finalized = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.errorMessage()));
        const State& st = *finalized.value();
        QCOMPARE(st.getMapSize(), QSize(12, 10));
        for (int dy = 0; dy < 10; ++dy) {
            for (int dx = 0; dx < 12; ++dx) {
                QCOMPARE(
                    st.getTileIndexFromMap(QPoint(dx, dy)),
                    session.previewState()->getTileIndexFromMap(QPoint(5 + dx, 4 + dy)));
                QCOMPARE(
                    st.getColorFromMap(QPoint(dx, dy)),
                    session.previewState()->getColorFromMap(QPoint(5 + dx, 4 + dy)));
            }
        }
        // ONLY hw 0 survives inside QRect(5, 4, 12, 10), shifted cleanly to (2, 2)!
        QCOMPARE(st.entityLayer(0).entities.size(), size_t { 1U });
        QCOMPARE(st.entityLayer(0).entities[0].x, uint16_t { 2U });
        QCOMPARE(st.entityLayer(0).entities[0].y, uint16_t { 2U });
    }

    // Selective-import parity: wantCharset = false (headless fallback) & wantMap = false (blank 40x25 + uncropped sprites).
    {
        vchar64::ViceMergeSelection sel;
        sel.importCharset = false;
        sel.importMap = false;
        sel.importSprites = true;
        sel.importEntities = true;

        const auto finalized = session.buildFinalizedNewProjectState(sel);
        QVERIFY(finalized.isOk());
        const State& st = *finalized.value();
        QCOMPARE(st.charset(), State::makeDefaultCharsetBuffer());
        QCOMPARE(st.getMapSize(), QSize(40, 25));
        QCOMPARE(st.getTileIndexFromMap(QPoint(0, 0)), 0x20);
        // Uncropped projection onto blank 40x25 restores all 3 sprites at (7,6), (1,1), (30,20).
        QCOMPARE(st.entityLayer(0).entities.size(), size_t { 3U });
        QCOMPARE(st.entityLayer(0).entities[0].x, uint16_t { 7U });
        QCOMPARE(st.entityLayer(0).entities[0].y, uint16_t { 6U });
    }

    // 4. Cropped buildFinalizedMergePayload() + ApplyViceMergeToState() + 1-step Undo/Redo,
    //    contrasted against uncropped re-projection path.
    {
        vchar64::ViceMergeSelection sel;
        sel.importMap = true;
        sel.mapMode = vchar64::ViceMapMergeMode::kAddNewMapTab;
        sel.newMapName = QStringLiteral("CroppedTab");
        sel.importSprites = true;
        sel.importEntities = true;

        const vchar64::ViceMergePayload payload = session.buildFinalizedMergePayload(sel);
        QVERIFY(payload.preservePreprojectedEntityCoords);
        QCOMPARE(payload.mapSize, QSize(12, 10));
        QCOMPARE(payload.entityLayer.entities.size(), size_t { 1U });
        QCOMPARE(payload.entityLayer.entities[0].x, uint16_t { 2U });
        QCOMPARE(payload.entityLayer.entities[0].y, uint16_t { 2U });

        State target;
        target.clearUndoStack();
        const auto merged = vchar64::ApplyViceMergeToState(target, payload, sel);
        QVERIFY2(merged.isOk(), qPrintable(merged.errorMessage()));
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));
        QCOMPARE(target.entityLayer(1).entities.size(), size_t { 1U });
        QCOMPARE(target.entityLayer(1).entities[0].x, uint16_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[0].y, uint16_t { 2U });

        target.undo();
        QCOMPARE(target.getMapCount(), 1);
        QVERIFY(target.entityTypes().empty());
        target.redo();
        QCOMPARE(target.getMapCount(), 2);
        QCOMPARE(target.getMapSize(1), QSize(12, 10));
        QCOMPARE(target.entityLayer(1).entities[0].x, uint16_t { 2U });
        QCOMPARE(target.entityLayer(1).entities[0].y, uint16_t { 2U });

        // Uncropped path: preservePreprojectedEntityCoords == false re-projects vicX/vicY cleanly.
        cfg.mapCropRect.reset();
        session.setConfig(cfg);
        const vchar64::ViceMergePayload uncropped_payload = session.buildFinalizedMergePayload(sel);
        QVERIFY(!uncropped_payload.preservePreprojectedEntityCoords);
        QCOMPARE(uncropped_payload.mapSize, QSize(40, 25));

        State uncropped_target;
        uncropped_target.clearUndoStack();
        const auto merged2 = vchar64::ApplyViceMergeToState(uncropped_target, uncropped_payload, sel);
        QVERIFY2(merged2.isOk(), qPrintable(merged2.errorMessage()));
        QCOMPARE(uncropped_target.entityLayer(1).entities.size(), size_t { 3U });
        QCOMPARE(uncropped_target.entityLayer(1).entities[0].x, uint16_t { 7U });
        QCOMPARE(uncropped_target.entityLayer(1).entities[0].y, uint16_t { 6U });
    }
}

void TestViceStudio::testStarterRecipeRamboGameplay()
{
    using vchar64::vice::ViceMapLayout;
    using vchar64::vice::ViceRipRecipe;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceSpriteRipMode;
    using vchar64::vice::ViceTileLayout;

    const QString recipe_path = SourcePath(QStringLiteral("examples/rambo_gameplay.vchar64vice.json"));
    const QString rambo_path = SourcePath(QStringLiteral("tests/rambo.vsf"));
    QVERIFY2(QFileInfo::exists(recipe_path), qPrintable(recipe_path));
    QVERIFY2(QFileInfo::exists(rambo_path), qPrintable(rambo_path));

    QFile recipe_file(recipe_path);
    QVERIFY2(recipe_file.open(QIODevice::ReadOnly), qPrintable(recipe_file.errorString()));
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
    QVERIFY(recipe.config.useTileTable);
    QCOMPARE(recipe.config.tileTableAddress, uint16_t { 0xEF00U });
    QCOMPARE(recipe.config.tileSize, QSize(8, 8));
    QCOMPARE(recipe.config.tileCount, 68);
    QCOMPARE(recipe.config.tileLayout, ViceTileLayout::kInterleavedRowMajorFlipY);
    QCOMPARE(recipe.config.mapRamAddress, int32_t { 0xE000 });
    QCOMPARE(recipe.config.mapSize, QSize(16, 238));
    QCOMPARE(recipe.config.mapLayout, ViceMapLayout::kRowMajorFlipY);
    QCOMPARE(recipe.config.mapCropRect, std::optional<QRect> { QRect(0, 119, 16, 119) });
    QCOMPARE(recipe.config.spriteMode, ViceSpriteRipMode::kRamBank);
    QCOMPARE(recipe.config.spriteBankAddress, uint16_t { 0x5440U });
    QCOMPARE(recipe.config.spriteCount, 135);
    QVERIFY(recipe.config.spriteBankMulticolor);
    QVERIFY(recipe.importSprites);
    QCOMPARE(recipe.paletteOverrides.vicBgColors, (std::optional<std::array<uint8_t, 4>> { { 11U, 0U, 8U, 0U } }));
    QCOMPARE(recipe.paletteOverrides.spriteMulticolors, (std::optional<std::array<uint8_t, 2>> { { 1U, 0U } }));
    QCOMPARE(recipe.paletteOverrides.globalForeground, std::optional<uint8_t> { 13U });

    const vchar64::Result<std::shared_ptr<const ViceSnapshot>> snap_res = ViceSnapshot::loadFromFile(rambo_path);
    QVERIFY2(snap_res.isOk(), qPrintable(snap_res.isOk() ? QString() : snap_res.errorMessage()));
    const std::shared_ptr<const ViceSnapshot> snap = snap_res.value();

    ViceRipSession session;
    session.setSnapshot(snap);
    session.setPaletteOverrides(recipe.paletteOverrides);
    session.setConfig(recipe.config);
    QVERIFY(session.syncDirtyStages() != 0U);
    QVERIFY(session.previewState() != nullptr);
    QCOMPARE(session.previewState()->getMapSize(), QSize(16, 238));
    QCOMPARE(session.effectiveMapCropRect(), std::optional<QRect> { QRect(0, 119, 16, 119) });

    vchar64::ViceMergeSelection sel;
    sel.importCharset = true;
    sel.importTileset = true;
    sel.importMap = true;
    sel.importVicColors = true;
    sel.importSprites = recipe.importSprites;
    sel.importEntities = recipe.importEntities;

    const vchar64::Result<std::unique_ptr<State>> finalized = session.buildFinalizedNewProjectState(sel);
    QVERIFY2(finalized.isOk(), qPrintable(finalized.isOk() ? QString() : finalized.errorMessage()));
    const State& st = *finalized.value();

    // Verify $D000 Multicolor charset bytes match snapshot RAM verbatim.
    QCOMPARE(st.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
    const uint8_t* const ram = snap->ramBankData(0);
    QCOMPARE(st.charset().size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
    QCOMPARE(std::memcmp(st.charset().data(), ram + 0xD000U, State::CHAR_BUFFER_SIZE), 0);

    // Verify $1745 gameplay palette ($D021=11, $D022=0, $D023=8, $D025=1, $D026=0, global FG=13).
    QCOMPARE(st.getGlobalColorForPen(State::PEN_BACKGROUND), 11);
    QCOMPARE(st.getGlobalColorForPen(State::PEN_MULTICOLOR1), 0);
    QCOMPARE(st.getGlobalColorForPen(State::PEN_MULTICOLOR2), 8);
    QCOMPARE(st.getGlobalColorForPen(State::PEN_FOREGROUND), 13);
    QCOMPARE(st.spriteBank().multicolor0, uint8_t { 1U });
    QCOMPARE(st.spriteBank().multicolor1, uint8_t { 0U });

    // Verify 68 8x8 Arbitrary Flip-Y tiles from $EF00.
    QCOMPARE(st.getTileProperties().size, QSize(8, 8));
    QCOMPARE(st.getTileProperties().layoutMode, State::TILE_LAYOUT_ARBITRARY);
    QCOMPARE(st.maxTiles(), 68);
    QCOMPARE(st.getTileCharIndex(0, 2, 0), 0x00);
    QCOMPARE(st.getTileCharIndex(0, 3, 0), 0x01);
    QCOMPARE(st.getTileCharIndex(0, 4, 0), 0x02);
    QCOMPARE(st.getTileCharIndex(0, 5, 0), 0x03);
    QCOMPARE(st.getTileCharIndex(0, 6, 0), 0x04);

    // Verify 16x119 cropped map isolating RAM half 0 ($E000..$E76F) under kRowMajorFlipY.
    QCOMPARE(st.getMapSize(), QSize(16, 119));
    for (int x = 0; x < 16; ++x) {
        QCOMPARE(st.getTileIndexFromMap(QPoint(x, 118)), static_cast<int>(ram[0xE000U + static_cast<size_t>(x)]));
        QCOMPARE(st.getTileIndexFromMap(QPoint(x, 0)), static_cast<int>(ram[0xE760U + static_cast<size_t>(x)]));
    }

    // Verify 135 Multicolor hardware sprites ripped from $5440.
    QCOMPARE(st.spriteBank().sprites.size(), size_t { 135U });
    int non_empty_sprites = 0;
    for (size_t i = 0U; i < st.spriteBank().sprites.size(); ++i) {
        const vchar64::HardwareSprite& sprite = st.spriteBank().sprites[i];
        QVERIFY(sprite.multicolor);
        QCOMPARE(std::memcmp(sprite.pixels.data(), ram + 0x5440U + i * 64U, 63U), 0);
        if (std::any_of(sprite.pixels.begin(), sprite.pixels.end(), [](uint8_t b) { return b != 0U; })) {
            ++non_empty_sprites;
        }
    }
    QVERIFY(non_empty_sprites >= 100);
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
    std::array<uint8_t, 1024> cram { };
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 40; ++x) {
            const size_t offset = static_cast<size_t>(y * 40 + x);
            (*ram)[0x0400U + offset] = static_cast<uint8_t>((y * 10 + x + 1) & 0xFF);
            cram[offset] = static_cast<uint8_t>((y + x + 1) & 0x0F);
        }
    }

    // Populate a 16-bit LE Flip-Y custom map at $E000 (4x3) with distinct values
    // so switching Custom Map -> Live Screen RAM -> Custom Map is unmistakably verifiable.
    constexpr uint32_t kCustomMapAddr = 0xE000U;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 4; ++col) {
            const size_t cell = static_cast<size_t>(row * 4 + col);
            const uint16_t val = static_cast<uint16_t>(20 + row * 10 + col);
            (*ram)[kCustomMapAddr + cell * 2U] = static_cast<uint8_t>(val & 0xFFU);
            (*ram)[kCustomMapAddr + cell * 2U + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
        }
    }

    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11U] = 0x1BU;
    vic_regs[0x16U] = 0x08U;
    vic_regs[0x18U] = 0x18U; // Screen $0400, Charset $2000

    const auto snap_res = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *ram },
        cram,
        vic_regs,
        0x03U,
        false,
        QStringLiteral("LiveScreenLayoutGateTest"));
    QVERIFY(snap_res.isOk());
    const std::shared_ptr<const ViceSnapshot> snap = snap_res.value();

    // 1. Direct RipMapBuffers() with mapRamAddress == -1 must ignore Flip-Y, Column-Major, and 16-bit LE.
    for (const ViceMapLayout stale_layout : { ViceMapLayout::kRowMajorFlipY, ViceMapLayout::kColumnMajor }) {
        ViceRipConfig cfg;
        cfg.charsetOrBitmapAddress = 0x2000U;
        cfg.screenRamAddress = 0x0400U;
        cfg.mapRamAddress = -1;
        cfg.mapSize = QSize(40, 25);
        cfg.mapLayout = stale_layout;
        cfg.map16BitLE = true;

        const vchar64::vice::RippedMapData ripped = vchar64::vice::RipMapBuffers(
            ram->data(),
            cram.data(),
            cfg);
        QCOMPARE(ripped.mapSize, QSize(40, 25));
        QCOMPARE(ripped.mapCells.size(), size_t { 1000U });
        for (int y = 0; y < 25; ++y) {
            for (int x = 0; x < 40; ++x) {
                const size_t offset = static_cast<size_t>(y * 40 + x);
                QCOMPARE(ripped.mapCells[offset], static_cast<uint16_t>((*ram)[0x0400U + offset]));
                QCOMPARE(ripped.colorCells[offset], cram[offset]);
            }
        }
    }

    // 2. ViceRipSession transition: Custom Flip-Y 16-bit Map -> Live Screen RAM -> back to Custom Map.
    ViceRipSession session;
    session.setSnapshot(snap);
    ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = 0x2000U;
    cfg.screenRamAddress = 0x0400U;
    cfg.mapRamAddress = static_cast<int32_t>(kCustomMapAddr);
    cfg.mapSize = QSize(4, 3);
    cfg.mapLayout = ViceMapLayout::kRowMajorFlipY;
    cfg.map16BitLE = true;
    session.setConfig(cfg);
    QVERIFY(session.syncDirtyStages() != 0U);
    QCOMPARE(session.previewState()->getMapSize(), QSize(4, 3));
    // Under kRowMajorFlipY, visual row 0 reads RAM row 2 (values 40..43).
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 40);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 2)), 20);

    // Switch back to Live Screen RAM leaving remembered mapLayout/map16BitLE set.
    cfg.mapRamAddress = -1;
    cfg.mapSize = QSize(40, 25);
    session.setConfig(cfg);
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
    cfg.mapRamAddress = static_cast<int32_t>(kCustomMapAddr);
    cfg.mapSize = QSize(4, 3);
    session.setConfig(cfg);
    QVERIFY(vchar64::vice::HasDirtyStage(session.syncDirtyStages(), RipDirtyStage::kMap));
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 0)), 40);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(0, 2)), 20);
}

void TestViceStudio::testBuildFinalizedNewProjectStateHonorsImportTilesetFalse()
{
    using vchar64::vice::ViceRipConfig;
    using vchar64::vice::ViceRipSession;
    using vchar64::vice::ViceSnapshot;
    using vchar64::vice::ViceSpriteRipMode;

    auto ram = std::make_unique<std::array<uint8_t, 65536>>();
    ram->fill(0U);
    for (size_t i = 0U; i < State::CHAR_BUFFER_SIZE; ++i) {
        (*ram)[0x2000U + i] = static_cast<uint8_t>((i + 0x11U) & 0xFFU);
    }

    // 300 2x2 arbitrary tiles at $3000 (1,200 bytes) and explicit non-default tile colors at $3800.
    constexpr uint16_t kTileTableAddr = 0x3000U;
    constexpr int32_t kTileColorsAddr = 0x3800;
    for (int tile = 0; tile < 300; ++tile) {
        for (int sub = 0; sub < 4; ++sub) {
            (*ram)[kTileTableAddr + static_cast<size_t>(tile * 4 + sub)] = static_cast<uint8_t>((tile + sub) & 0xFF);
        }
        (*ram)[static_cast<size_t>(kTileColorsAddr + tile)] = 0x05U; // Green (non-default)
    }

    // 16-bit LE 8x6 custom map at $4000 mixing valid <256 indices and >=256 arbitrary indices.
    constexpr int32_t kMapAddr = 0x4000;
    const std::array<uint16_t, 4> pattern { 12U, 256U, 42U, 299U };
    for (size_t cell = 0U; cell < 48U; ++cell) {
        const uint16_t val = pattern[cell % pattern.size()];
        (*ram)[static_cast<size_t>(kMapAddr) + cell * 2U] = static_cast<uint8_t>(val & 0xFFU);
        (*ram)[static_cast<size_t>(kMapAddr) + cell * 2U + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
    }

    // Active sprite 0 at $07F8 -> $5000, positioned at vicX=68, vicY=88:
    //   2x2 tiles (16x16 px) -> (3, 3)
    //   1x1 tiles (8x8 px)   -> (7, 6)
    (*ram)[0x07F8U] = 0x40U; // Bank 0 + $1000
    (*ram)[0x1000U] = 0xFFU;

    std::array<uint8_t, 1024> cram { };
    cram.fill(0x0EU);
    std::array<uint8_t, 64> vic_regs { };
    vic_regs[0x11U] = 0x1BU;
    vic_regs[0x15U] = 0x01U;
    vic_regs[0x16U] = 0x08U;
    vic_regs[0x18U] = 0x18U;
    vic_regs[0x00U] = 68U;
    vic_regs[0x01U] = 88U;

    const auto snap_res = ViceSnapshot::fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> { *ram },
        cram,
        vic_regs,
        0x03U,
        false,
        QStringLiteral("ImportTilesetFalseTest"));
    QVERIFY(snap_res.isOk());

    ViceRipSession session;
    session.setSnapshot(snap_res.value());
    ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = 0x2000U;
    cfg.screenRamAddress = 0x0400U;
    cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
    cfg.useTileTable = true;
    cfg.tileTableAddress = kTileTableAddr;
    cfg.tileSize = QSize(2, 2);
    cfg.tileCount = 300;
    cfg.tileOrCharColorRamAddress = kTileColorsAddr;
    cfg.mapRamAddress = kMapAddr;
    cfg.mapSize = QSize(8, 6);
    cfg.map16BitLE = true;
    cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
    cfg.placeActiveSpritesAsEntities = true;
    session.setConfig(cfg);
    QVERIFY(session.syncDirtyStages() != 0U);
    QVERIFY(session.previewState()->isArbitraryTileLayout());
    QCOMPARE(session.previewState()->maxTiles(), 300);
    QCOMPARE(session.previewState()->tileColors()[0], uint8_t { 0x05U });
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(1, 0)), 256);
    QCOMPARE(session.previewState()->getTileIndexFromMap(QPoint(3, 0)), 299);
    QCOMPARE(session.previewState()->entityLayer(0).entities[0].x, uint16_t { 3U });
    QCOMPARE(session.previewState()->entityLayer(0).entities[0].y, uint16_t { 3U });

    // Case A: importTileset == false && importMap == false -> clean 1x1 Formulaic, default tile colors,
    // blank 40x25 (0x20) map, and entities projected against 1x1 (8x8 px) tiles at (7, 6).
    {
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = false;
        sel.importMap = false;
        sel.importVicColors = true;
        sel.importSprites = true;
        sel.importEntities = true;

        const auto res = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        const State& st = *res.value();
        QVERIFY(!st.isArbitraryTileLayout());
        QCOMPARE(st.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(st.getTileProperties().size, QSize(1, 1));
        QCOMPARE(st.maxTiles(), 256);
        QVERIFY(st.tileTable().empty());
        QCOMPARE(st.tileColors()[0], State::TILE_COLORS_DEFAULT);
        QCOMPARE(st.getMapSize(), QSize(40, 25));
        QCOMPARE(st.getTileIndexFromMap(QPoint(0, 0)), 0x20);
        QCOMPARE(st.entityLayer(0).entities.size(), size_t { 1U });
        QCOMPARE(st.entityLayer(0).entities[0].x, uint16_t { 7U });
        QCOMPARE(st.entityLayer(0).entities[0].y, uint16_t { 6U });
    }

    // Case B: headless caller requests importMap == true WITHOUT importTileset -> resets to 1x1 Formulaic
    // and clamps every map cell >= 256 to 0 while preserving cells < 256.
    {
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = false;
        sel.importMap = true;
        sel.importVicColors = true;

        const auto res = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        const State& st = *res.value();
        QVERIFY(!st.isArbitraryTileLayout());
        QCOMPARE(st.getTileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(st.getTileProperties().size, QSize(1, 1));
        QVERIFY(st.tileTable().empty());
        QCOMPARE(st.tileColors()[0], State::TILE_COLORS_DEFAULT);
        QCOMPARE(st.getMapSize(), QSize(8, 6));
        QCOMPARE(st.getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(st.getTileIndexFromMap(QPoint(1, 0)), 0); // 256 clamped -> 0
        QCOMPARE(st.getTileIndexFromMap(QPoint(2, 0)), 42);
        QCOMPARE(st.getTileIndexFromMap(QPoint(3, 0)), 0); // 299 clamped -> 0
        for (const uint16_t cell : st.map()) {
            QVERIFY(cell < 256U);
        }
    }

    // Case C: cropped map + importTileset == false also clamps >= 256 cells cleanly.
    {
        cfg.mapCropRect = QRect(0, 0, 4, 3);
        session.setConfig(cfg);
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = false;
        sel.importMap = true;

        const auto res = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        const State& st = *res.value();
        QVERIFY(!st.isArbitraryTileLayout());
        QVERIFY(st.tileTable().empty());
        QCOMPARE(st.getMapSize(), QSize(4, 3));
        QCOMPARE(st.getTileIndexFromMap(QPoint(0, 0)), 12);
        QCOMPARE(st.getTileIndexFromMap(QPoint(1, 0)), 0);
        QCOMPARE(st.getTileIndexFromMap(QPoint(2, 0)), 42);
        QCOMPARE(st.getTileIndexFromMap(QPoint(3, 0)), 0);
        for (const uint16_t cell : st.map()) {
            QVERIFY(cell < 256U);
        }
    }

    // Case D: control check — importTileset == true preserves the full 300 x 2x2 Arbitrary tileset & cells >= 256.
    {
        cfg.mapCropRect.reset();
        session.setConfig(cfg);
        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = true;
        sel.importMap = true;

        const auto res = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        const State& st = *res.value();
        QVERIFY(st.isArbitraryTileLayout());
        QCOMPARE(st.getTileProperties().size, QSize(2, 2));
        QCOMPARE(st.maxTiles(), 300);
        QCOMPARE(st.tileColors()[0], uint8_t { 0x05U });
        QCOMPARE(st.getTileIndexFromMap(QPoint(1, 0)), 256);
        QCOMPARE(st.getTileIndexFromMap(QPoint(3, 0)), 299);
    }
}

void TestViceStudio::testPonytailAuditRegressions()
{
    using namespace vchar64::vice;

    // 1. Finding #1: ViceRipSession::setConfig() clears stale mapCropRect on
    //    Live Screen RAM `screenRamAddress` scrubs (`mapRamAddress < 0`) and
    //    Custom Map `map16BitLE` toggles (`mapRamAddress >= 0`), while preserving
    //    the crop across unrelated changes.
    {
        const QString rambo_path = SourcePath(QStringLiteral("tests/rambo.vsf"));
        const auto snap_res = ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY2(snap_res.isOk(), qPrintable(snap_res.isOk() ? QString() : snap_res.errorMessage()));

        ViceRipSession session;
        session.setSnapshot(snap_res.value());
        ViceRipConfig cfg = ViceRipSession::makeDefaultConfig(*snap_res.value());
        cfg.mapRamAddress = -1;
        cfg.screenRamAddress = 0x0400U;
        cfg.mapSize = QSize(40, 25);
        cfg.map16BitLE = false;
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);

        // Attach crop in Live Screen RAM mode.
        cfg.mapCropRect = QRect(4, 2, 16, 10);
        session.setConfig(cfg);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(4, 2, 16, 10)));
        QCOMPARE(session.effectiveMapCropRect(), std::optional<QRect>(QRect(4, 2, 16, 10)));

        // Control: toggling map16BitLE while in Live Screen RAM mode must NOT clear crop.
        cfg.map16BitLE = true;
        session.setConfig(cfg);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(4, 2, 16, 10)));

        // Scrubbing screenRamAddress in Live Screen RAM mode MUST clear stale mapCropRect.
        cfg.screenRamAddress = 0x4000U;
        session.setConfig(cfg);
        QVERIFY(!session.config().mapCropRect.has_value());
        QVERIFY(!session.effectiveMapCropRect().has_value());

        // Switch to Custom Map mode and attach a new crop.
        cfg.mapRamAddress = 0xE000;
        cfg.mapSize = QSize(16, 32);
        cfg.map16BitLE = false;
        cfg.mapCropRect.reset();
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);

        cfg.mapCropRect = QRect(2, 4, 8, 12);
        session.setConfig(cfg);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(2, 4, 8, 12)));

        // Control: scrubbing screenRamAddress while in Custom Map mode must NOT clear crop.
        cfg.screenRamAddress = 0x0800U;
        session.setConfig(cfg);
        QCOMPARE(session.config().mapCropRect, std::optional<QRect>(QRect(2, 4, 8, 12)));

        // Toggling map16BitLE in Custom Map mode MUST clear stale mapCropRect.
        cfg.map16BitLE = true;
        session.setConfig(cfg);
        QVERIFY(!session.config().mapCropRect.has_value());
        QVERIFY(!session.effectiveMapCropRect().has_value());
    }

    // 2. Finding #7: Pass-B map discovery excludes Pass-A charsets and high-confidence
    //    sprite banks so zero-padded sprite runs and charsets do not masquerade as maps.
    {
        const QString rambo_path = SourcePath(QStringLiteral("tests/rambo.vsf"));
        const auto snap_res = ViceSnapshot::loadFromFile(rambo_path);
        QVERIFY(snap_res.isOk());

        const ViceAnalysisResult pass_a = AnalyzeViceSnapshot(*snap_res.value(), 0);
        QVERIFY(!pass_a.wasCanceled);
        QVERIFY(!pass_a.charsets.empty());
        QVERIFY(!pass_a.spriteBanks.empty());

        std::vector<std::pair<int, int>> exclude_ranges;
        for (const CharsetDiscovery& cs : pass_a.charsets) {
            exclude_ranges.emplace_back(static_cast<int>(cs.address), 2048);
        }
        for (const SpriteBankDiscovery& bank : pass_a.spriteBanks) {
            if (bank.padZeroRatio >= 0.25 || bank.spriteCount >= 16) {
                exclude_ranges.emplace_back(
                    static_cast<int>(bank.startAddress),
                    static_cast<int>(bank.endAddress - static_cast<uint32_t>(bank.startAddress)));
            }
        }

        const ViceMapScanResult pass_b = ScanViceMapDiscoveries(
            *snap_res.value(),
            0,
            255,
            ViceMapLayout::kRowMajor,
            exclude_ranges);
        QVERIFY(!pass_b.wasCanceled);
        for (const MapDiscovery& disc : pass_b.mapDiscoveries) {
            const uint32_t disc_start = static_cast<uint32_t>(disc.address);
            const uint32_t disc_end = disc_start + static_cast<uint32_t>(std::max(1, disc.byteLength));
            // Must not overlap Rambo's $5440..$7600 sprite bank or $D000/$7800 charsets.
            QVERIFY2(
                disc_end <= 0x5440U || disc_start >= 0x7600U,
                qPrintable(QStringLiteral("Pass-B map $%1 (%2 B) overlapped sprite bank $5440-$7600")
                        .arg(disc.address, 4, 16, QLatin1Char('0'))
                        .arg(disc.byteLength)));
            QVERIFY(disc_end <= 0xD000U || disc_start >= 0xD800U);
            QVERIFY(disc_end <= 0x7800U || disc_start >= 0x8000U);
        }
    }

    // 3. Finding #11: Headless buildFinalizedNewProjectState() with importTileset == false,
    //    importMap == true, importEntities == true on a cropped multi-char map must
    //    re-project entities at 1x1 tile pitch before shifting by (-crop.x(), -crop.y()).
    {
        auto ram = std::make_unique<std::array<uint8_t, 65536>>();
        ram->fill(0U);

        constexpr uint16_t kTileTableAddr = 0x3000U;
        constexpr uint16_t kMapAddr = 0x4000U;
        for (int t = 0; t < 16; ++t) {
            for (int k = 0; k < 4; ++k) {
                (*ram)[static_cast<size_t>(kTileTableAddr) + static_cast<size_t>(t * 4 + k)] = static_cast<uint8_t>(t);
            }
        }
        for (size_t i = 0U; i < 80U; ++i) {
            (*ram)[static_cast<size_t>(kMapAddr) + i] = static_cast<uint8_t>(i % 16U);
        }

        // Active Sprite 0 at vicX = 68, vicY = 88:
        //   center px = (68 - 24 + 12, 88 - 50 + 10) = (56, 48)
        //   2x2 tiles (16x16 px) -> (3, 3)
        //   1x1 tiles (8x8 px)   -> (7, 6)
        (*ram)[0x07F8U] = 0x40U;
        (*ram)[0x1000U] = 0xFFU;

        std::array<uint8_t, 1024> cram { };
        cram.fill(0x0EU);
        std::array<uint8_t, 64> vic_regs { };
        vic_regs[0x11U] = 0x1BU;
        vic_regs[0x15U] = 0x01U;
        vic_regs[0x16U] = 0x08U;
        vic_regs[0x18U] = 0x18U;
        vic_regs[0x00U] = 68U;
        vic_regs[0x01U] = 88U;

        const auto snap_res = ViceSnapshot::fromRawMemory(
            std::vector<std::array<uint8_t, 65536>> { *ram },
            cram,
            vic_regs,
            0x03U,
            false,
            QStringLiteral("CroppedDropTilesetEntityTest"));
        QVERIFY(snap_res.isOk());

        ViceRipSession session;
        session.setSnapshot(snap_res.value());
        ViceRipConfig cfg;
        cfg.charsetOrBitmapAddress = 0x2000U;
        cfg.screenRamAddress = 0x0400U;
        cfg.useTileTable = true;
        cfg.tileTableAddress = kTileTableAddr;
        cfg.tileSize = QSize(2, 2);
        cfg.tileCount = 16;
        cfg.mapRamAddress = kMapAddr;
        cfg.mapSize = QSize(10, 8);
        cfg.spriteMode = ViceSpriteRipMode::kActiveVicSprites;
        cfg.placeActiveSpritesAsEntities = true;
        session.setConfig(cfg);
        QVERIFY(session.syncDirtyStages() != 0U);
        QCOMPARE(session.previewState()->entityLayer(0).entities[0].x, uint16_t { 3U });
        QCOMPARE(session.previewState()->entityLayer(0).entities[0].y, uint16_t { 3U });

        // Crop QRect(2, 2, 6, 6) covers (7, 6) -> shifted to (5, 4), NOT old 2x2 (3, 3) -> (1, 1).
        cfg.mapCropRect = QRect(2, 2, 6, 6);
        session.setConfig(cfg);

        vchar64::ViceMergeSelection sel;
        sel.importCharset = true;
        sel.importTileset = false;
        sel.importMap = true;
        sel.importVicColors = true;
        sel.importSprites = true;
        sel.importEntities = true;

        const auto res = session.buildFinalizedNewProjectState(sel);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.errorMessage()));
        const State& st = *res.value();
        QCOMPARE(st.getTileProperties().size, QSize(1, 1));
        QCOMPARE(st.getMapSize(), QSize(6, 6));
        QCOMPARE(st.entityLayer(0).entities.size(), size_t { 1U });
        QCOMPARE(st.entityLayer(0).entities[0].x, uint16_t { 5U });
        QCOMPARE(st.entityLayer(0).entities[0].y, uint16_t { 4U });

        // Crop QRect(0, 0, 4, 4) contains old 2x2 (3, 3) but excludes 1x1 (7, 6) -> 0 entities.
        cfg.mapCropRect = QRect(0, 0, 4, 4);
        session.setConfig(cfg);
        const auto res_out = session.buildFinalizedNewProjectState(sel);
        QVERIFY(res_out.isOk());
        QVERIFY(res_out.value()->entityLayer(0).entities.empty());
    }
}

QTEST_GUILESS_MAIN(TestViceStudio)
#include "tst_vice_studio.moc"
