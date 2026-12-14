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

/**
 * @file tst_clipboard_and_network.cpp
 * @brief Headless `QTest` suite verifying `ClipboardCodec`, `ServerPreview` TCP wire framing, and `AutoUpdater`.
 *
 * Exercises `VC64CLIP` v1 clipboard fuzzing and bounds rejection, loopback TCP
 * `vchar64d` Contiki wire framing (`TYPE_HELLO`, `TYPE_SET_CHARS` `<= 64`-glyph
 * chunking, `TYPE_SET_MEM` `<= 512`-byte chunking, `TYPE_PING` ACK gating and
 * back-pressure flushing, active-document isolation, and socket teardown cleanup),
 * and `AutoUpdater` HTTPS enforcement plus semantic version ordering (`parseSemVer` / `isRemoteNewer`).
 */

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QGuiApplication>
#include <QHostAddress>
#include <QIODevice>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <QtEndian>
#include <QtTest>

#include "autoupdater.h"
#include "core/clipboardcodec.h"
#include "preview/c64previewlayout.h"
#include "serverpreview.h"
#include "serverprotocol.h"
#include "state.h"

namespace {

constexpr char kClipMagic[8] = { 'V', 'C', '6', '4', 'C', 'L', 'I', 'P' };

struct ParsedWirePacket {
    uint8_t type = 0;
    uint16_t addrOrIdx = 0;
    uint16_t count = 0;
    uint8_t valueOrToken = 0;
    QByteArray payload;
    QByteArray rawFrame;
    int wireByteSize = 0;
};

[[nodiscard]] uint16_t readUint16LE(const QByteArray& buf, qsizetype offset) noexcept
{
    uint16_t raw = 0;
    std::memcpy(&raw, buf.constData() + offset, sizeof(raw));
    return qFromLittleEndian(raw);
}

/**
 * @brief Incrementally parses complete Contiki `vchar64d` frames from `rxStream`.
 *
 * Leaves any trailing partial frame in `rxStream` so TCP stream fragmentation
 * across `readyRead` chunks is handled deterministically.
 */
[[nodiscard]] bool consumeWirePackets(
    QByteArray& rxStream,
    std::vector<ParsedWirePacket>& outPackets,
    QString& outError)
{
    while (!rxStream.isEmpty()) {
        const auto type = static_cast<uint8_t>(rxStream.at(0));
        ParsedWirePacket pkt;
        pkt.type = type;

        switch (type) {
        case TYPE_HELLO: {
            if (rxStream.size() < 2) {
                return true;
            }
            pkt.valueOrToken = static_cast<uint8_t>(rxStream.at(1));
            pkt.wireByteSize = 2;
            break;
        }
        case TYPE_SET_BYTE_FOR_CHAR: {
            if (rxStream.size() < 4) {
                return true;
            }
            pkt.addrOrIdx = readUint16LE(rxStream, 1);
            pkt.valueOrToken = static_cast<uint8_t>(rxStream.at(3));
            pkt.wireByteSize = 4;
            break;
        }
        case TYPE_SET_CHAR: {
            if (rxStream.size() < 10) {
                return true;
            }
            pkt.addrOrIdx = static_cast<uint8_t>(rxStream.at(1));
            pkt.count = 1;
            pkt.payload = rxStream.mid(2, 8);
            pkt.wireByteSize = 10;
            break;
        }
        case TYPE_SET_CHARS: {
            if (rxStream.size() < 3) {
                return true;
            }
            const auto charIdx = static_cast<uint8_t>(rxStream.at(1));
            const auto charCount = static_cast<uint8_t>(rxStream.at(2));
            const qsizetype payloadBytes = static_cast<qsizetype>(charCount) * 8;
            if (rxStream.size() < 3 + payloadBytes) {
                return true;
            }
            pkt.addrOrIdx = charIdx;
            pkt.count = charCount;
            pkt.payload = rxStream.mid(3, payloadBytes);
            pkt.wireByteSize = static_cast<int>(3 + payloadBytes);
            break;
        }
        case TYPE_SET_MEM: {
            if (rxStream.size() < 5) {
                return true;
            }
            const uint16_t addr = readUint16LE(rxStream, 1);
            const uint16_t count = readUint16LE(rxStream, 3);
            if (rxStream.size() < 5 + static_cast<qsizetype>(count)) {
                return true;
            }
            pkt.addrOrIdx = addr;
            pkt.count = count;
            pkt.payload = rxStream.mid(5, static_cast<qsizetype>(count));
            pkt.wireByteSize = 5 + static_cast<int>(count);
            break;
        }
        case TYPE_POKE: {
            if (rxStream.size() < 4) {
                return true;
            }
            pkt.addrOrIdx = readUint16LE(rxStream, 1);
            pkt.valueOrToken = static_cast<uint8_t>(rxStream.at(3));
            pkt.wireByteSize = 4;
            break;
        }
        case TYPE_FILL: {
            if (rxStream.size() < 6) {
                return true;
            }
            pkt.addrOrIdx = readUint16LE(rxStream, 1);
            pkt.valueOrToken = static_cast<uint8_t>(rxStream.at(3));
            pkt.count = readUint16LE(rxStream, 4);
            pkt.wireByteSize = 6;
            break;
        }
        case TYPE_PING:
        case TYPE_PONG: {
            if (rxStream.size() < 2) {
                return true;
            }
            pkt.valueOrToken = static_cast<uint8_t>(rxStream.at(1));
            pkt.wireByteSize = 2;
            break;
        }
        case TYPE_BYEBYE: {
            pkt.wireByteSize = 1;
            break;
        }
        default: {
            outError = QStringLiteral("Unknown wire packet type: %1").arg(static_cast<int>(type));
            return false;
        }
        }

        pkt.rawFrame = rxStream.left(pkt.wireByteSize);
        rxStream.remove(0, pkt.wireByteSize);
        outPackets.push_back(std::move(pkt));
    }

    return true;
}

/**
 * @brief Loopback mock of Contiki `server/vchar64d.c` tracking 1,400-byte uIP windows.
 */
class MockContikiPreviewServer final : public QObject {
    Q_OBJECT

public:
    explicit MockContikiPreviewServer(QTcpSocket* socket, bool autoPong = true, QObject* parent = nullptr)
        : QObject(parent)
        , _socket(socket)
        , _autoPong(autoPong)
    {
        QObject::connect(_socket, &QIODevice::readyRead, this, &MockContikiPreviewServer::onReadyRead);
        if (_socket->bytesAvailable() > 0) {
            onReadyRead();
        }
    }

    void setAutoPong(bool enabled)
    {
        _autoPong = enabled;
        if (_autoPong) {
            flushPendingPongs();
        }
    }

    void flushPendingPongs()
    {
        while (!_pendingPongTokens.empty()) {
            const uint8_t token = _pendingPongTokens.front();
            _pendingPongTokens.erase(_pendingPongTokens.begin());
            sendPong(token);
        }
    }

    void sendPong(uint8_t token)
    {
        QByteArray pong(2, '\0');
        pong[0] = static_cast<char>(static_cast<uint8_t>(TYPE_PONG));
        pong[1] = static_cast<char>(token);
        _currentWindowBytes = 0;
        _socket->write(pong);
        _socket->flush();
    }

    void clearRecordedPackets()
    {
        _packets.clear();
    }

    [[nodiscard]] bool hasPacket(uint8_t type, uint16_t addrOrIdx) const noexcept
    {
        return std::any_of(_packets.begin(), _packets.end(), [type, addrOrIdx](const ParsedWirePacket& p) {
            return p.type == type && p.addrOrIdx == addrOrIdx;
        });
    }

    [[nodiscard]] const std::vector<ParsedWirePacket>& packets() const noexcept { return _packets; }
    [[nodiscard]] int maxObservedWindowBytes() const noexcept { return _maxObservedWindowBytes; }
    [[nodiscard]] const QString& parseError() const noexcept { return _parseError; }
    [[nodiscard]] const std::vector<uint8_t>& pendingPongTokens() const noexcept { return _pendingPongTokens; }

private slots:
    void onReadyRead()
    {
        _rxStream.append(_socket->readAll());
        std::vector<ParsedWirePacket> newlyParsed;
        if (!consumeWirePackets(_rxStream, newlyParsed, _parseError)) {
            return;
        }

        for (ParsedWirePacket& pkt : newlyParsed) {
            _currentWindowBytes += pkt.wireByteSize;
            _maxObservedWindowBytes = std::max(_maxObservedWindowBytes, _currentWindowBytes);

            if (pkt.type == static_cast<uint8_t>(TYPE_PING)) {
                if (_autoPong) {
                    sendPong(pkt.valueOrToken);
                } else {
                    _pendingPongTokens.push_back(pkt.valueOrToken);
                }
            }
            _packets.push_back(std::move(pkt));
        }
    }

private:
    QTcpSocket* _socket = nullptr;
    bool _autoPong = true;
    QByteArray _rxStream;
    std::vector<ParsedWirePacket> _packets;
    std::vector<uint8_t> _pendingPongTokens;
    int _currentWindowBytes = 0;
    int _maxObservedWindowBytes = 0;
    QString _parseError;
};

// Reusable loopback TCP harness connecting a local ServerPreview to a MockContikiPreviewServer.
struct LoopbackPreviewHarness {
    QTcpServer server;
    ServerPreview preview;
    QTcpSocket* serverSocket = nullptr;
    std::unique_ptr<MockContikiPreviewServer> contiki;

    bool connectWithState(State* state, bool auto_pong = true, bool wait_initial_sync = true)
    {
        if (!server.listen(QHostAddress::LocalHost, 0)) {
            return false;
        }
        preview.setActiveState(state);
        preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
        const bool connected = QTest::qWaitFor(
            [this]() { return server.hasPendingConnections() && preview.isConnected(); },
            3000);
        if (!connected) {
            return false;
        }
        serverSocket = server.nextPendingConnection();
        if (serverSocket == nullptr) {
            return false;
        }
        contiki = std::make_unique<MockContikiPreviewServer>(serverSocket, auto_pong, &server);
        if (wait_initial_sync && auto_pong && state != nullptr && !state->isBitmapMode()) {
            return QTest::qWaitFor(
                [this]() {
                    return !preview.isAwaitingPong()
                        && preview.queuedBytes() == 0U
                        && contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U);
                },
                3000);
        }
        return true;
    }
};

[[nodiscard]] QByteArray buildRawClipEnvelope(
    const char magic8[8],
    uint32_t version,
    int32_t bufferType,
    int32_t offset,
    int32_t blockSize,
    int32_t skip,
    int32_t count,
    int32_t sourceRowWidth,
    int32_t tileWidth,
    int32_t tileHeight,
    int32_t interleaved,
    const QByteArray& body)
{
    QByteArray out;
    QDataStream stream(&out, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.writeRawData(magic8, 8);
    stream << version
           << bufferType
           << offset
           << blockSize
           << skip
           << count
           << sourceRowWidth
           << tileWidth
           << tileHeight
           << interleaved;
    if (!body.isEmpty()) {
        stream.writeRawData(body.constData(), static_cast<int>(body.size()));
    }
    return out;
}

[[nodiscard]] QByteArray buildRawClipEnvelopeV4(
    const char* magic8,
    uint32_t version,
    int32_t bufferType,
    int32_t offset,
    int32_t blockSize,
    int32_t skip,
    int32_t count,
    int32_t sourceRowWidth,
    int32_t tileWidth,
    int32_t tileHeight,
    int32_t interleaved,
    uint8_t layoutMode,
    uint32_t tileCount,
    const QByteArray& body)
{
    QByteArray out;
    QDataStream stream(&out, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.writeRawData(magic8, 8);
    stream << version
           << bufferType
           << offset
           << blockSize
           << skip
           << count
           << sourceRowWidth
           << tileWidth
           << tileHeight
           << interleaved
           << layoutMode
           << uint8_t { 0U }
           << uint8_t { 0U }
           << uint8_t { 0U }
           << tileCount;
    if (!body.isEmpty()) {
        stream.writeRawData(body.constData(), static_cast<int>(body.size()));
    }
    return out;
}

} // namespace

class TestClipboardAndNetwork : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testClipboardCodecRoundTripsCharsTilesAndMap();
    void testClipboardCodecV3MapColorsAndV2BackwardsCompat();
    void testClipboardCodecFromStateSelectionPerCharOnly();
    void testClipboardCodecV3MalformedAndTruncatedRejection();
    void testClipboardCodecV4ArbitraryTilesAnd16BitMapRoundTrip();
    void testPasteLegacyCharOffsetVsExplicitTileIndexPayload();
    void testCutAndPasteCommandsDualPlaneUndoRedo();
    void testC64PreviewColorRamInPerCharMode();
    void testClipboardCodecEcmBankMirroring();
    void testClipboardCodecCrossMapCopyPaste();
    void testClipboardCodecAdversarialFuzzRejection();
    void testC64PreviewBuildersAll64TileSizesAnd7x4_7x7Regressions();
    void testServerPreviewAsyncConnectAnd1400BytePingPongBarrier();
    void testServerPreviewProtoFillEndianPens012AndTilePropsRefresh();
    void testServerPreview256KiBStalledModemBackpressureCoalescing();
    void testServerPreviewEcmSafeModeTransitionsAndD024Pokes();
    void testServerPreviewEcmTileUpdatedDedupAndBytesUpdatedClamping();
    void testC64PreviewBuildersArbitraryAndFitGuard();
    void testServerPreviewArbitraryTileUpdatedAndCompositionUpdated();
    void testAutoUpdaterOfflineHttpsSchemeEnforcement();
    void testAutoUpdaterOffline64KiBStreamingCap();
    void testAutoUpdaterHtmlSanitizationStrictHttpsUrlAndSignals();
    void testClipboardCodecV5BitmapCharset16BitTilesAndScreenColors();
    void testClipboardCodecInterleavedMax255Enforcement();
    void testServerPreviewBitmapModeGuardNoWirePackets();
    void testServerPreviewFlushesQueuedTextPacketsWhenEnteringBitmapMode();
    void testClipboardCodec32x32ArbitraryRoundTripAndPaste();
    void testC64PreviewBuilders32x13And32x32BoundsSafety();
    void testLivePreviewPerCharDefColorRamAndServerPackets();
    void testClipboardCodecCharsMetadataPreservationAndBackCompat();
    void testClipboardCodecTightMapOffsetAndSkipRejection();
    void testServerPreviewErrorsTimeoutsFragmentationAndResync();
    void testServerPreviewSkipsIdenticalColorRamOnTileSelection();
    void testClipboardCodecV5AdversarialRejection();

private:
    QTemporaryDir _tempSettingsDir;
};

void TestClipboardAndNetwork::initTestCase()
{
    // Verify QTEST_GUILESS_MAIN instantiates QCoreApplication (never QGuiApplication / QApplication).
    QVERIFY(QCoreApplication::instance() != nullptr);
    QVERIFY(qobject_cast<QGuiApplication*>(QCoreApplication::instance()) == nullptr);

    QVERIFY(_tempSettingsDir.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, _tempSettingsDir.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, _tempSettingsDir.path());

    QCoreApplication::setOrganizationName(QStringLiteral("RetroMoeTestM3"));
    QCoreApplication::setApplicationName(QStringLiteral("VChar64HeadlessSuite4"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));

    qRegisterMetaType<UpdateInfo>();
}

void TestClipboardAndNetwork::cleanupTestCase()
{
    ServerPreview::deleteInstance();

    // Enforce zero QSettings side effects across all vchar64_net operations.
    const QDir settingsDir(_tempSettingsDir.path());
    QVERIFY2(
        settingsDir.isEmpty(),
        qPrintable(QStringLiteral("Expected zero QSettings writes in %1, found: %2")
                .arg(_tempSettingsDir.path(), settingsDir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).join(QLatin1Char(',')))));
}

void TestClipboardAndNetwork::testClipboardCodecRoundTripsCharsTilesAndMap()
{
    QCOMPARE(
        QString::fromUtf8(ClipboardCodec::kMimeType),
        QStringLiteral("application/x-vchar64-clip-v2"));
    QCOMPARE(ClipboardCodec::kFormatVersion, 5U);

    // (A) CHARS round-trip (offset=5, blockSize=8, skip=8, count=4)
    {
        ClipboardPayload charsPayload;
        charsPayload.type = State::CopyRange::CHARS;
        charsPayload.offset = 5;
        charsPayload.blockSize = 8;
        charsPayload.skip = 8;
        charsPayload.count = 4;
        charsPayload.sourceRowWidth = 32;
        charsPayload.tileProperties = State::TileProperties { QSize(1, 1), 1 };
        for (size_t i = 0; i < charsPayload.charset.size(); ++i) {
            charsPayload.charset[i] = static_cast<uint8_t>((i * 29U + 7U) & 0xFFU);
        }
        charsPayload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
            charsPayload.tileColors[i] = static_cast<uint8_t>((i + 3U) & 0x0FU);
        }

        const QByteArray raw = ClipboardCodec::serialize(charsPayload);
        const auto decodedRes = ClipboardCodec::deserialize(raw);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));

        const ClipboardPayload& decoded = decodedRes.value();
        QCOMPARE(decoded.type, State::CopyRange::CHARS);
        QCOMPARE(decoded.offset, 5);
        QCOMPARE(decoded.blockSize, 8);
        QCOMPARE(decoded.skip, 8);
        QCOMPARE(decoded.count, 4);
        QCOMPARE(decoded.sourceRowWidth, 32);
        QCOMPARE(decoded.tileProperties, charsPayload.tileProperties);
        QCOMPARE(decoded.charset, charsPayload.charset);
        QCOMPARE(decoded.tileColors, charsPayload.tileColors);
        QVERIFY(decoded.mapCells.empty());
        QVERIFY(decoded.mapColors.empty());
    }

    // (B) TILES round-trip (tw=3, th=2, interleaved=42, non-black tileColors)
    {
        ClipboardPayload tilesPayload;
        tilesPayload.type = State::CopyRange::TILES;
        tilesPayload.offset = 2;
        tilesPayload.blockSize = 3;
        tilesPayload.skip = 5;
        tilesPayload.count = 4;
        tilesPayload.sourceRowWidth = 8;
        tilesPayload.tileProperties = State::TileProperties { QSize(3, 2), 42 };
        for (size_t i = 0; i < tilesPayload.charset.size(); ++i) {
            tilesPayload.charset[i] = static_cast<uint8_t>((255U - (i & 0xFFU)) ^ 0x5AU);
        }
        tilesPayload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
            tilesPayload.tileColors[i] = static_cast<uint8_t>(1U + (i % 15U));
        }

        const QByteArray raw = ClipboardCodec::serialize(tilesPayload);
        const auto decodedRes = ClipboardCodec::deserialize(raw);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));

        const ClipboardPayload& decoded = decodedRes.value();
        QCOMPARE(decoded.type, State::CopyRange::TILES);
        QCOMPARE(decoded.offset, 2);
        QCOMPARE(decoded.blockSize, 3);
        QCOMPARE(decoded.skip, 5);
        QCOMPARE(decoded.count, 4);
        QCOMPARE(decoded.sourceRowWidth, 8);
        QCOMPARE(decoded.tileProperties.size, QSize(3, 2));
        QCOMPARE(decoded.tileProperties.interleaved, 42);
        QCOMPARE(decoded.charset, tilesPayload.charset);
        QCOMPARE(decoded.tileColors, tilesPayload.tileColors);
        QVERIFY(decoded.mapCells.empty());
        QVERIFY(decoded.mapColors.empty());
    }

    // (C) MAP round-trip (sourceRowWidth=12, blockSize=12, skip=28, count=5, 60 map bytes)
    {
        ClipboardPayload mapPayload;
        mapPayload.type = State::CopyRange::MAP;
        mapPayload.offset = 0;
        mapPayload.blockSize = 12;
        mapPayload.skip = 28;
        mapPayload.count = 5;
        mapPayload.sourceRowWidth = 12;
        mapPayload.tileProperties = State::TileProperties { QSize(2, 2), 1 };
        mapPayload.mapCells.resize(200U);
        for (size_t i = 0; i < mapPayload.mapCells.size(); ++i) {
            mapPayload.mapCells[i] = static_cast<uint8_t>((i * 41U + 13U) & 0xFFU);
        }
        // Also test compact 60-byte contiguous selection (skip=0, offset=0, blockSize=12, count=5)
        ClipboardPayload compactMapPayload = mapPayload;
        compactMapPayload.skip = 0;
        compactMapPayload.mapCells.resize(60U);
        for (size_t i = 0; i < compactMapPayload.mapCells.size(); ++i) {
            compactMapPayload.mapCells[i] = static_cast<uint8_t>((i * 17U + 9U) & 0xFFU);
        }

        for (const ClipboardPayload& candidate : { compactMapPayload, mapPayload }) {
            const QByteArray raw = ClipboardCodec::serialize(candidate);
            const auto decodedRes = ClipboardCodec::deserialize(raw);
            QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));

            const ClipboardPayload& decoded = decodedRes.value();
            QCOMPARE(decoded.type, State::CopyRange::MAP);
            QCOMPARE(decoded.offset, candidate.offset);
            QCOMPARE(decoded.blockSize, candidate.blockSize);
            QCOMPARE(decoded.skip, candidate.skip);
            QCOMPARE(decoded.count, candidate.count);
            QCOMPARE(decoded.sourceRowWidth, 12);
            QCOMPARE(decoded.tileProperties, candidate.tileProperties);
            QCOMPARE(decoded.mapCells, candidate.mapCells);
            QVERIFY(decoded.mapColors.empty());
        }
    }
}

void TestClipboardAndNetwork::testClipboardCodecV3MapColorsAndV2BackwardsCompat()
{
    // 1. v3 MAP with mapColors carrying dirty high-nibble values -> masked & 0x0FU.
    {
        ClipboardPayload payload;
        payload.type = State::CopyRange::MAP;
        payload.offset = 0;
        payload.blockSize = 4;
        payload.skip = 0;
        payload.count = 3;
        payload.sourceRowWidth = 4;
        payload.tileProperties = State::TileProperties { QSize(1, 1), 1 };
        payload.mapCells = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U };
        payload.mapColors = { 0xA5U, 0xFFU, 0x10U, 0x01U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U };

        const QByteArray raw = ClipboardCodec::serialize(payload);
        const auto decodedRes = ClipboardCodec::deserialize(raw);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
        const ClipboardPayload& decoded = decodedRes.value();
        QCOMPARE(decoded.mapCells, payload.mapCells);
        QCOMPARE(decoded.mapColors.size(), static_cast<size_t>(12));
        QCOMPARE(decoded.mapColors[0], static_cast<uint8_t>(0x05U));
        QCOMPARE(decoded.mapColors[1], static_cast<uint8_t>(0x0FU));
        QCOMPARE(decoded.mapColors[2], static_cast<uint8_t>(0x00U));
        for (const uint8_t color : decoded.mapColors) {
            QVERIFY(color <= 0x0FU);
        }
    }

    // 2. v3 MAP with empty mapColors (color_bytes == 0U).
    {
        ClipboardPayload payload;
        payload.type = State::CopyRange::MAP;
        payload.blockSize = 2;
        payload.count = 2;
        payload.sourceRowWidth = 2;
        payload.mapCells = { 1U, 2U, 3U, 4U };

        const auto decodedRes = ClipboardCodec::deserialize(ClipboardCodec::serialize(payload));
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
        QCOMPARE(decodedRes.value().mapCells, payload.mapCells);
        QVERIFY(decodedRes.value().mapColors.empty());
    }

    // 3. v2 backwards compatibility for MAP and CHARS payloads.
    {
        QByteArray v2MapBody;
        QDataStream s(&v2MapBody, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s.setVersion(QDataStream::Qt_6_0);
        s << static_cast<uint32_t>(4U);
        v2MapBody.append(QByteArray::fromHex("01020304"));
        const QByteArray v2Map = buildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 2, 0, 2, 2, 1, 1, 1, v2MapBody);
        const auto decodedMap = ClipboardCodec::deserialize(v2Map);
        QVERIFY2(decodedMap.isOk(), qPrintable(decodedMap.errorMessage()));
        QCOMPARE(decodedMap.value().mapCells, (State::MapBuffer { 1U, 2U, 3U, 4U }));
        QVERIFY(decodedMap.value().mapColors.empty());

        QByteArray v2CharsBody;
        QDataStream cs(&v2CharsBody, QIODevice::WriteOnly);
        cs.setByteOrder(QDataStream::LittleEndian);
        cs.setVersion(QDataStream::Qt_6_0);
        cs << static_cast<uint32_t>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount);
        v2CharsBody.append(QByteArray(State::CHAR_BUFFER_SIZE, '\x33'));
        v2CharsBody.append(QByteArray(State::kLegacyTileColorsCount, '\x07'));
        const QByteArray v2Chars = buildRawClipEnvelope(
            kClipMagic, 2U, 0, 0, 4, 0, 1, 32, 1, 1, 1, v2CharsBody);
        const auto decodedChars = ClipboardCodec::deserialize(v2Chars);
        QVERIFY2(decodedChars.isOk(), qPrintable(decodedChars.errorMessage()));
        QVERIFY(decodedChars.value().mapColors.empty());
    }
}

void TestClipboardAndNetwork::testClipboardCodecFromStateSelectionPerCharOnly()
{
    State state(QString(), QSize(5, 4));
    State::MapBuffer tiles(20U);
    State::ColorMapBuffer colors(20U);
    for (size_t i = 0U; i < 20U; ++i) {
        tiles[i] = static_cast<uint16_t>(i + 1U);
        colors[i] = static_cast<uint8_t>((i * 3U + 1U) & 0x0FU);
    }
    QVERIFY(state.replaceMap(QSize(5, 4), tiles, colors));

    State::CopyRange sel { };
    sel.type = State::CopyRange::MAP;
    sel.offset = 1 * 5 + 1; // (1, 1)
    sel.blockSize = 3;
    sel.skip = 2;
    sel.count = 2;
    sel.sourceRowWidth = 5;

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    QVERIFY(ClipboardCodec::fromStateSelection(state, sel).mapColors.empty());

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(ClipboardCodec::fromStateSelection(state, sel).mapColors.empty());

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    const ClipboardPayload perCharPayload = ClipboardCodec::fromStateSelection(state, sel);
    const std::vector<uint8_t> expectedColors = {
        colors[6],
        colors[7],
        colors[8],
        colors[11],
        colors[12],
        colors[13],
    };
    QCOMPARE(perCharPayload.mapColors, expectedColors);
}

void TestClipboardAndNetwork::testClipboardCodecV3MalformedAndTruncatedRejection()
{
    auto makeMapEnvelope = [](uint32_t byteCount, const QByteArray& trailer) {
        QByteArray body;
        QDataStream s(&body, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s.setVersion(QDataStream::Qt_6_0);
        s << byteCount;
        body.append(QByteArray(static_cast<qsizetype>(byteCount), '\x11'));
        body.append(trailer);
        return buildRawClipEnvelope(kClipMagic, 3U, 2, 0, 2, 0, 2, 2, 1, 1, 1, body);
    };

    // 1. Missing 4-byte color_bytes trailer.
    QVERIFY(!ClipboardCodec::deserialize(makeMapEnvelope(4U, QByteArray { })).isOk());

    // 2. color_bytes != 0 && color_bytes != byte_count.
    {
        QByteArray trailer;
        QDataStream ts(&trailer, QIODevice::WriteOnly);
        ts.setByteOrder(QDataStream::LittleEndian);
        ts.setVersion(QDataStream::Qt_6_0);
        ts << static_cast<uint32_t>(3U);
        trailer.append(QByteArray(3, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(makeMapEnvelope(4U, trailer)).isOk());
    }

    // 3. Truncated mapColors (color_bytes == 4, only 2 bytes present).
    {
        QByteArray trailer;
        QDataStream ts(&trailer, QIODevice::WriteOnly);
        ts.setByteOrder(QDataStream::LittleEndian);
        ts.setVersion(QDataStream::Qt_6_0);
        ts << static_cast<uint32_t>(4U);
        trailer.append(QByteArray(2, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(makeMapEnvelope(4U, trailer)).isOk());
    }

    // 4. Extra trailing bytes after mapColors.
    {
        QByteArray trailer;
        QDataStream ts(&trailer, QIODevice::WriteOnly);
        ts.setByteOrder(QDataStream::LittleEndian);
        ts.setVersion(QDataStream::Qt_6_0);
        ts << static_cast<uint32_t>(4U);
        trailer.append(QByteArray(5, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(makeMapEnvelope(4U, trailer)).isOk());
    }

    // 5. Extra trailing bytes on v3 CHARS/TILES.
    {
        QByteArray body;
        QDataStream s(&body, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s.setVersion(QDataStream::Qt_6_0);
        s << static_cast<uint32_t>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount);
        body.append(QByteArray(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount, '\x22'));
        body.append('\x00');
        const QByteArray extraChars = buildRawClipEnvelope(
            kClipMagic, 3U, 0, 0, 4, 0, 1, 32, 1, 1, 1, body);
        QVERIFY(!ClipboardCodec::deserialize(extraChars).isOk());
    }
}

void TestClipboardAndNetwork::testCutAndPasteCommandsDualPlaneUndoRedo()
{
    State state(QString(), QSize(6, 4));
    const State::MapBuffer map0Tiles(24U, 0x05U);
    const State::ColorMapBuffer map0Colors(24U, 0x03U);
    State::MapBuffer map1Tiles(24U, 0x40U);
    State::ColorMapBuffer map1Colors(24U, 0x09U);
    for (size_t i = 0U; i < 24U; ++i) {
        map1Tiles[i] = static_cast<uint16_t>(0x40U + i);
        map1Colors[i] = static_cast<uint8_t>((i + 1U) & 0x0FU);
    }
    QVERIFY(state.replaceMaps(QSize(6, 4), { map0Tiles, map1Tiles }, { map0Colors, map1Colors }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.clearUndoStack();

    // 1. Cross-map paste with mapColors from Map 1 (1,1) 2x2 onto Map 0 (2,1).
    State::CopyRange sel { };
    sel.type = State::CopyRange::MAP;
    sel.offset = 1 * 6 + 1;
    sel.blockSize = 2;
    sel.skip = 4;
    sel.count = 2;
    sel.sourceRowWidth = 6;
    state.setMapIndex(1);
    const ClipboardPayload clip = ClipboardCodec::fromStateSelection(state, sel);
    QCOMPARE(clip.mapColors.size(), static_cast<size_t>(4));

    state.setMapIndex(0);
    state.paste(1 * 6 + 2, clip);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), static_cast<int>(map1Tiles[7]));
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(map1Colors[7]));
    QCOMPARE(state.getColorFromMap(0, QPoint(3, 2)), static_cast<int>(map1Colors[14]));
    QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 3);

    // Undo/redo restores both planes cleanly.
    state.undo();
    QCOMPARE(state.mapAt(0), map0Tiles);
    QCOMPARE(state.colorMapAt(0), map0Colors);
    state.redo();
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(map1Colors[7]));

    // 2. Tile-only paste (empty mapColors) leaves target _colorMaps untouched.
    const State::ColorMapBuffer colorsBeforeTileOnly = state.colorMapAt(0);
    ClipboardPayload tileOnlyClip = clip;
    tileOnlyClip.mapColors.clear();
    state.paste(0, tileOnlyClip);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), static_cast<int>(map1Tiles[7]));
    QCOMPARE(state.colorMapAt(0), colorsBeforeTileOnly);

    // 3. CutCommand in PER_CHAR clears tiles to 0U and resets colors to TILE_COLORS_DEFAULT.
    const State::MapBuffer tilesBeforeCut = state.mapAt(0);
    const State::ColorMapBuffer colorsBeforeCut = state.colorMapAt(0);
    State::CopyRange cutSel { };
    cutSel.type = State::CopyRange::MAP;
    cutSel.offset = 1 * 6 + 2;
    cutSel.blockSize = 2;
    cutSel.skip = 4;
    cutSel.count = 2;
    cutSel.sourceRowWidth = 6;
    state.cut(cutSel);
    for (int y = 1; y <= 2; ++y) {
        for (int x = 2; x <= 3; ++x) {
            QCOMPARE(state.getTileIndexFromMap(0, QPoint(x, y)), 0);
            QCOMPARE(state.getColorFromMap(0, QPoint(x, y)), static_cast<int>(State::TILE_COLORS_DEFAULT));
        }
    }
    state.undo();
    QCOMPARE(state.mapAt(0), tilesBeforeCut);
    QCOMPARE(state.colorMapAt(0), colorsBeforeCut);
    state.redo();
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 0);
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(State::TILE_COLORS_DEFAULT));
}

void TestClipboardAndNetwork::testC64PreviewColorRamInPerCharMode()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U); // Yellow
    for (int t = 0; t < State::TILE_COLORS_BUFFER_SIZE; ++t) {
        state.setTileColorDirect(t, 2U); // Stale PER_TILE Red must be ignored
    }

    const std::array<QSize, 4> tileSizes = {
        QSize(1, 1),
        QSize(2, 2),
        QSize(7, 4),
        QSize(7, 7),
    };
    for (const QSize& tileSize : tileSizes) {
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { tileSize, 1 }));
        const auto colorRam = vchar64::buildC64PreviewColorRam(state);
        QCOMPARE(colorRam.size(), static_cast<size_t>(1000));
        for (size_t idx = 0U; idx < 1000U; ++idx) {
            QCOMPARE(colorRam[idx], static_cast<uint8_t>(7U));
        }
    }
}

void TestClipboardAndNetwork::testClipboardCodecAdversarialFuzzRejection()
{
    const QByteArray dummyCharsBody(
        static_cast<qsizetype>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount),
        '\x11');

    // (1) Empty buffer
    QVERIFY(!ClipboardCodec::deserialize(QByteArray { }).isOk());

    // (2) Raw sizeof(State::CopyRange) C-struct bytes
    {
        State::CopyRange legacyStruct { };
        legacyStruct.offset = 0;
        legacyStruct.blockSize = 8;
        legacyStruct.count = 1;
        legacyStruct.type = State::CopyRange::CHARS;
        legacyStruct.tileProperties = State::TileProperties { QSize(1, 1), 1 };
        QByteArray rawStruct(reinterpret_cast<const char*>(&legacyStruct), sizeof(legacyStruct));
        QVERIFY(!ClipboardCodec::deserialize(rawStruct).isOk());
    }

    // (3) Bad magic "VC64NOPE"
    {
        constexpr char badMagic[8] = { 'V', 'C', '6', '4', 'N', 'O', 'P', 'E' };
        const QByteArray bad = buildRawClipEnvelope(
            badMagic, 2U, 0, 0, 1, 0, 1, 32, 1, 1, 1, dummyCharsBody);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (4) Unsupported versions 1 and 99
    for (uint32_t badVer : { 1U, 99U }) {
        const QByteArray bad = buildRawClipEnvelope(
            kClipMagic, badVer, 0, 0, 1, 0, 1, 32, 1, 1, 1, dummyCharsBody);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (5) Out-of-range BufferType = 77 and -1
    for (int32_t badType : { 77, -1 }) {
        const QByteArray bad = buildRawClipEnvelope(
            kClipMagic, 2U, badType, 0, 1, 0, 1, 32, 1, 1, 1, dummyCharsBody);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (6) Negative offset = -1, blockSize = -4, skip = -1, count = INT_MIN
    {
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 0, -1, 1, 0, 1, 32, 1, 1, 1, dummyCharsBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 0, 0, -4, 0, 1, 32, 1, 1, 1, dummyCharsBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 0, 0, 1, -1, 1, 32, 1, 1, 1, dummyCharsBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 0, 0, 1, 0, INT_MIN, 32, 1, 1, 1, dummyCharsBody))
                .isOk());
    }

    // (7) Invalid tile dimensions: (tw=0, th=2), (tw=33, th=33), and bad interleaved
    {
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 1, 0, 1, 0, 1, 8, 0, 2, 1, dummyCharsBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(
                kClipMagic,
                2U,
                1,
                0,
                1,
                0,
                1,
                8,
                State::MAX_TILE_WIDTH + 1,
                State::MAX_TILE_HEIGHT + 1,
                1,
                dummyCharsBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelope(kClipMagic, 2U, 1, 0, 1, 0, 1, 8, 2, 2, 0, dummyCharsBody))
                .isOk());
    }

    // (8) Integer-overflowing MAP dimensions: blockSize = 65536, count = 65536 (4 GiB > kMaxMapCells)
    {
        QByteArray mapBody;
        QDataStream bodyStream(&mapBody, QIODevice::WriteOnly);
        bodyStream.setByteOrder(QDataStream::LittleEndian);
        bodyStream.setVersion(QDataStream::Qt_6_0);
        bodyStream << static_cast<uint32_t>(64U);
        mapBody.append(QByteArray(64, '\x00'));

        const QByteArray hugeSpan = buildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 65536, 0, 65536, 65536, 1, 1, 1, mapBody);
        QVERIFY(!ClipboardCodec::deserialize(hugeSpan).isOk());

        // Also test declaredMapSize > 16 MiB cap before allocation
        QByteArray hugeDeclaredBody;
        QDataStream hugeBodyStream(&hugeDeclaredBody, QIODevice::WriteOnly);
        hugeBodyStream.setByteOrder(QDataStream::LittleEndian);
        hugeBodyStream.setVersion(QDataStream::Qt_6_0);
        hugeBodyStream << static_cast<uint32_t>(20U * 1024U * 1024U);
        hugeDeclaredBody.append(QByteArray(64, '\x00'));

        const QByteArray hugeDeclared = buildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 1, 0, 1, 1, 1, 1, 1, hugeDeclaredBody);
        QVERIFY(!ClipboardCodec::deserialize(hugeDeclared).isOk());
    }

    // (9) Truncated payload (declared = 2048, actual = 64 bytes)
    {
        QByteArray truncatedMapBody;
        QDataStream ts(&truncatedMapBody, QIODevice::WriteOnly);
        ts.setByteOrder(QDataStream::LittleEndian);
        ts.setVersion(QDataStream::Qt_6_0);
        ts << static_cast<uint32_t>(2048U);
        truncatedMapBody.append(QByteArray(64, '\x2A'));

        const QByteArray truncatedMap = buildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 32, 0, 64, 32, 1, 1, 1, truncatedMapBody);
        QVERIFY(!ClipboardCodec::deserialize(truncatedMap).isOk());

        const QByteArray truncatedChars = buildRawClipEnvelope(
            kClipMagic, 2U, 0, 0, 8, 0, 1, 32, 1, 1, 1, QByteArray(64, '\x2A'));
        QVERIFY(!ClipboardCodec::deserialize(truncatedChars).isOk());
    }

    // (10) Deterministic PRNG fuzz buffers (0..512 bytes, 500 iterations)
    {
        std::mt19937 rng(0x56433634U);
        std::uniform_int_distribution<int> lenDist(0, 512);
        std::uniform_int_distribution<int> byteDist(0, 255);

        for (int iter = 0; iter < 500; ++iter) {
            const int len = lenDist(rng);
            QByteArray fuzz(len, '\0');
            for (int b = 0; b < len; ++b) {
                fuzz[b] = static_cast<char>(static_cast<uint8_t>(byteDist(rng)));
            }
            const auto res = ClipboardCodec::deserialize(fuzz);
            QVERIFY(!res.isOk());
        }
    }
}

void TestClipboardAndNetwork::testC64PreviewBuildersAll64TileSizesAnd7x4_7x7Regressions()
{
    State state;

    // Sweep all 64 tile sizes (1x1..8x8) x interleaved in {1, maxTiles} x {GLOBAL, PER_TILE}
    for (int tw = 1; tw <= 8; ++tw) {
        for (int th = 1; th <= 8; ++th) {
            const int maxInterleaved = std::min(256 / (tw * th), State::kMaxInterleaved);
            const std::array<int, 2> interleaves { 1, maxInterleaved };

            for (const int interleaved : interleaves) {
                const State::TileProperties props { QSize(tw, th), interleaved };
                QVERIFY(state.setTilePropertiesDirect(props));

                // (1) FOREGROUND_COLOR_GLOBAL (pen = 3)
                state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
                state.setPenColorDirect(State::PEN_FOREGROUND, 3U);

                const auto screen = buildC64PreviewScreen(state);
                const auto globalColors = buildC64PreviewColorRam(state);
                QCOMPARE(screen.size(), 1000U);
                QCOMPARE(globalColors.size(), 1000U);

                // Rows 0..7: cols 0..31 == 0..255, cols 32..39 == 0x20
                for (int r = 0; r < 8; ++r) {
                    for (int c = 0; c < 32; ++c) {
                        const auto idx = static_cast<size_t>(r * 40 + c);
                        QCOMPARE(screen[idx], static_cast<uint8_t>(r * 32 + c));
                    }
                    for (int c = 32; c < 40; ++c) {
                        const auto idx = static_cast<size_t>(r * 40 + c);
                        QCOMPARE(screen[idx], static_cast<uint8_t>(0x20U));
                    }
                }

                // Rows 8..11 ([320..480)): all 0x20
                for (size_t idx = 320U; idx < 480U; ++idx) {
                    QCOMPARE(screen[idx], static_cast<uint8_t>(0x20U));
                }

                for (size_t idx = 0; idx < 1000U; ++idx) {
                    QCOMPARE(globalColors[idx], static_cast<uint8_t>(3U));
                }

                // (2) FOREGROUND_COLOR_PER_TILE with high-nibble bits set before State masking
                state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
                for (int t = 0; t < State::TILE_COLORS_BUFFER_SIZE; ++t) {
                    state.setTileColorDirect(t, static_cast<uint8_t>((static_cast<unsigned int>(t) % 16U) | 0xF0U));
                }

                const auto perTileColors = buildC64PreviewColorRam(state);
                for (size_t idx = 0; idx < 1000U; ++idx) {
                    QVERIFY(perTileColors[idx] <= 0x0FU);
                }
            }
        }
    }

    // Explicit regression check #1: 7x4 tiles (9 tiles = 4 + 4 + 1 across rows 12..23)
    {
        const State::TileProperties props7x4 { QSize(7, 4), 1 };
        const auto screen7x4 = buildC64PreviewScreen(props7x4);

        // Tile #0 starts at row 12, col 0 -> char 0; Tile #3 at row 12, col 21 -> char 84
        QCOMPARE(screen7x4[12U * 40U + 0U], static_cast<uint8_t>(0U));
        QCOMPARE(screen7x4[12U * 40U + 21U], static_cast<uint8_t>(3U * 28U));
        // Cols 28..39 in rows 12..19 remain 0x20 because 28 + 7 = 35 > 32 wraps to col 0!
        for (int r = 12; r < 20; ++r) {
            for (int c = 28; c < 40; ++c) {
                QCOMPARE(screen7x4[static_cast<size_t>(r * 40 + c)], static_cast<uint8_t>(0x20U));
            }
        }
        // Tile #8 (9th tile) lands at row 20..23, cols 0..6 (chars 224..251)
        QCOMPARE(screen7x4[20U * 40U + 0U], static_cast<uint8_t>(8U * 28U));
        QCOMPARE(screen7x4[23U * 40U + 6U], static_cast<uint8_t>(8U * 28U + 27U));
        for (int r = 20; r <= 23; ++r) {
            for (int c = 7; c < 40; ++c) {
                QCOMPARE(screen7x4[static_cast<size_t>(r * 40 + c)], static_cast<uint8_t>(0x20U));
            }
        }
        // Row 24 ([960..1000)) untouched (0x20)
        for (size_t idx = 960U; idx < 1000U; ++idx) {
            QCOMPARE(screen7x4[idx], static_cast<uint8_t>(0x20U));
        }
    }

    // Explicit regression check #2: 7x7 tiles (5 tiles exist, 4 fit in rows 12..18;
    // tile #4 at row 19 has 19 + 7 = 26 > 25 and is rejected whole without partial writes!)
    {
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(7, 7), 1 }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        for (int t = 0; t < 5; ++t) {
            state.setTileColorDirect(t, static_cast<uint8_t>(t + 1));
        }

        const auto screen7x7 = buildC64PreviewScreen(state);
        const auto color7x7 = buildC64PreviewColorRam(state);

        // Tiles 0..3 occupy rows 12..18, cols 0..27
        QCOMPARE(screen7x7[12U * 40U + 0U], static_cast<uint8_t>(0U));
        QCOMPARE(screen7x7[18U * 40U + 27U], static_cast<uint8_t>(3U * 49U + 48U));
        QCOMPARE(color7x7[12U * 40U + 0U], static_cast<uint8_t>(1U));
        QCOMPARE(color7x7[18U * 40U + 27U], static_cast<uint8_t>(4U));

        // Rows 19..24 ([760..1000)) must have ZERO partial tile glyphs (all 0x20, default color 0x08)!
        for (size_t idx = 760U; idx < 1000U; ++idx) {
            QCOMPARE(screen7x7[idx], static_cast<uint8_t>(0x20U));
            QCOMPARE(color7x7[idx], static_cast<uint8_t>(0x08U));
        }
    }
}

void TestClipboardAndNetwork::testServerPreviewAsyncConnectAnd1400BytePingPongBarrier()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    State state;
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setPenColorDirect(State::PEN_BACKGROUND, 6U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 9U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 10U);

    State::CharsetBuffer customCharset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < customCharset.size(); ++i) {
        customCharset[i] = static_cast<uint8_t>((i * 19U + 5U) & 0xFFU);
    }
    state.setCharsetBytes(customCharset.data(), customCharset.size());
    for (int t = 0; t < 64; ++t) {
        state.setTileColorDirect(t, static_cast<uint8_t>((t + 2) & 0x0F));
    }

    ServerPreview preview;
    preview.setActiveState(&state);
    QCOMPARE(preview.activeState(), &state);

    QSignalSpy connectedSpy(&preview, &ServerPreview::previewConnected);
    QSignalSpy errorSpy(&preview, &ServerPreview::previewError);

    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());

    QTRY_VERIFY(server.hasPendingConnections());
    QTcpSocket* serverSocket = server.nextPendingConnection();
    QVERIFY(serverSocket != nullptr);
    QTRY_COMPARE(connectedSpy.count(), 1);
    QCOMPARE(errorSpy.count(), 0);
    QVERIFY(preview.isConnected());

    // First window MUST pause after 128-char TYPE_SET_CHARS (1,027 B) + 2B TYPE_PING = 1,029 bytes!
    QTRY_COMPARE(serverSocket->bytesAvailable(), 1029);
    QVERIFY(preview.isAwaitingPong());

    MockContikiPreviewServer contiki(serverSocket, /*autoPong=*/false);
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QCOMPARE(contiki.packets().size(), 2U);
    QCOMPARE(contiki.maxObservedWindowBytes(), 1029);

    const ParsedWirePacket& chunk0 = contiki.packets()[0];
    QCOMPARE(chunk0.type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(chunk0.addrOrIdx, static_cast<uint16_t>(0U));
    QCOMPARE(chunk0.count, static_cast<uint16_t>(128U));
    QCOMPARE(chunk0.payload.size(), 1024);
    QCOMPARE(
        std::memcmp(chunk0.payload.constData(), customCharset.data(), 1024U),
        0);

    const ParsedWirePacket& ping0 = contiki.packets()[1];
    QCOMPARE(ping0.type, static_cast<uint8_t>(TYPE_PING));
    QCOMPARE(contiki.pendingPongTokens().size(), 1U);

    // Enable auto-PONG and verify the rest of the initial sync drains within <= 1,400B windows!
    contiki.setAutoPong(true);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY2(
        contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE,
        qPrintable(QStringLiteral("Window exceeded 1,400B: %1").arg(contiki.maxObservedWindowBytes())));

    bool sawSecondCharsChunk = false;
    bool sawScreenSliceA5E0 = false;
    bool sawColorSliceD9E0 = false;

    const auto expectedScreen = buildC64PreviewScreen(state);
    const auto expectedColorRam = buildC64PreviewColorRam(state);

    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && pkt.addrOrIdx == 128U
            && pkt.count == 128U) {
            sawSecondCharsChunk = true;
            QCOMPARE(pkt.payload.size(), 1024);
            QCOMPARE(
                std::memcmp(pkt.payload.constData(), customCharset.data() + 1024U, 1024U),
                0);
        } else if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM)
            && pkt.addrOrIdx == 0xA5E0U
            && pkt.count == 520U) {
            sawScreenSliceA5E0 = true;
            QCOMPARE(
                std::memcmp(pkt.payload.constData(), expectedScreen.data() + 480U, 520U),
                0);
        } else if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM)
            && pkt.addrOrIdx == 0xD9E0U
            && pkt.count == 520U) {
            sawColorSliceD9E0 = true;
            QCOMPARE(
                std::memcmp(pkt.payload.constData(), expectedColorRam.data() + 480U, 520U),
                0);
        }
    }

    QVERIFY(sawSecondCharsChunk);
    QVERIFY(sawScreenSliceA5E0);
    QVERIFY(sawColorSliceD9E0);

    // Also verify active-document switching via setActiveState(&stateB) detaches old state cleanly.
    // Note: because 1,054 unacknowledged bytes from Window #3 are still in flight, ServerPreview
    // rightly emits a 2-byte TYPE_PING barrier before stateB's 1,027-byte TYPE_SET_CHARS chunk 0!
    contiki.clearRecordedPackets();
    State stateB;
    const uint8_t sentinelB = 0xA5U;
    stateB.setCharsetBytes(&sentinelB, 1U);
    preview.setActiveState(&stateB);

    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool sawStateBChars = false;
    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && pkt.addrOrIdx == 0U
            && pkt.count == 128U) {
            sawStateBChars = true;
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(0)), sentinelB);
        }
    }
    QVERIFY(sawStateBChars);

    contiki.clearRecordedPackets();
    state.setColorForPen(State::PEN_BACKGROUND, 3);
    // TCP ordering fence on active stateB: if detached `state` emitted any wire
    // bytes, they would arrive ahead of stateB's $D021 poke.
    stateB.setColorForPen(State::PEN_BACKGROUND, 11);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    // PEN_BACKGROUND emits exactly $D020 (border) and $D021 (background); zero packets from detached `state`.
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(2U));
    QCOMPARE(contiki.packets()[0].addrOrIdx, static_cast<uint16_t>(0xD020U));
    QCOMPARE(contiki.packets()[0].valueOrToken, static_cast<uint8_t>(11U));
    QCOMPARE(contiki.packets()[1].addrOrIdx, static_cast<uint16_t>(0xD021U));
    QCOMPARE(contiki.packets()[1].valueOrToken, static_cast<uint8_t>(11U));

    QSignalSpy disconnectedSpy(&preview, &ServerPreview::previewDisconnected);
    preview.disconnectPreview();
    QTRY_COMPARE(disconnectedSpy.count(), 1);
}

void TestClipboardAndNetwork::testServerPreviewProtoFillEndianPens012AndTilePropsRefresh()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    // Initialize starting pen colors distinct from {2, 5, 7, 14} so setColorForPen mutates all 4 pens.
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 0U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 0U);
    state.setPenColorDirect(State::PEN_FOREGROUND, 1U);

    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;
    contiki.clearRecordedPackets();

    // (1) PEN_BACKGROUND (2), PEN_MULTICOLOR1 (5), PEN_MULTICOLOR2 (7), PEN_FOREGROUND (14)
    state.setColorForPen(State::PEN_BACKGROUND, 2);
    state.setColorForPen(State::PEN_MULTICOLOR1, 5);
    state.setColorForPen(State::PEN_MULTICOLOR2, 7);
    state.setColorForPen(State::PEN_FOREGROUND, 14);

    // (2) Toggle Multicolor ON -> pokes 0xD016 with 0x18
    state.setMulticolorMode(true);

    // (3) Change TileProperties from 1x1 to 7x4 -> 520-byte TYPE_SET_MEM to 0xA5E0
    state.setTileProperties(State::TileProperties { QSize(7, 4), 1 });

    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool sawD020Bg = false;
    bool sawD021Bg = false;
    bool sawD022Mc1 = false;
    bool sawD023Mc2 = false;
    bool sawD800Fill1000LE = false;
    bool sawD016Multicolor = false;
    bool sawA5E0TileProps7x4 = false;

    const QByteArray expectedPokeD020("\x05\x20\xD0\x02", 4);
    const QByteArray expectedPokeD021("\x05\x21\xD0\x02", 4);
    const QByteArray expectedFillD800("\x06\x00\xD8\x0E\xE8\x03", 6);
    const auto expected7x4Screen = buildC64PreviewScreen(state);

    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_POKE)) {
            if (pkt.addrOrIdx == 0xD020U && pkt.valueOrToken == 2U) {
                QCOMPARE(pkt.rawFrame, expectedPokeD020);
                sawD020Bg = true;
            } else if (pkt.addrOrIdx == 0xD021U && pkt.valueOrToken == 2U) {
                QCOMPARE(pkt.rawFrame, expectedPokeD021);
                sawD021Bg = true;
            } else if (pkt.addrOrIdx == 0xD022U && pkt.valueOrToken == 5U) {
                sawD022Mc1 = true;
            } else if (pkt.addrOrIdx == 0xD023U && pkt.valueOrToken == 7U) {
                sawD023Mc2 = true;
            } else if (pkt.addrOrIdx == 0xD016U && pkt.valueOrToken == 0x18U) {
                sawD016Multicolor = true;
            }
        } else if (pkt.type == static_cast<uint8_t>(TYPE_FILL)) {
            if (pkt.addrOrIdx == 0xD800U && pkt.valueOrToken == 14U && pkt.count == 1000U) {
                QCOMPARE(pkt.rawFrame, expectedFillD800);
                sawD800Fill1000LE = true;
            }
        } else if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM)) {
            if (pkt.addrOrIdx == 0xA5E0U && pkt.count == 520U) {
                QCOMPARE(static_cast<uint8_t>(pkt.rawFrame.at(1)), static_cast<uint8_t>(0xE0U));
                QCOMPARE(static_cast<uint8_t>(pkt.rawFrame.at(2)), static_cast<uint8_t>(0xA5U));
                QCOMPARE(static_cast<uint8_t>(pkt.rawFrame.at(3)), static_cast<uint8_t>(0x08U));
                QCOMPARE(static_cast<uint8_t>(pkt.rawFrame.at(4)), static_cast<uint8_t>(0x02U));
                sawA5E0TileProps7x4 = true;
                QCOMPARE(
                    std::memcmp(pkt.payload.constData(), expected7x4Screen.data() + 480U, 520U),
                    0);
            }
        }
    }

    QVERIFY(sawD020Bg);
    QVERIFY(sawD021Bg);
    QVERIFY(sawD022Mc1);
    QVERIFY(sawD023Mc2);
    QVERIFY(sawD800Fill1000LE);
    QVERIFY(sawD016Multicolor);
    QVERIFY(sawA5E0TileProps7x4);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testServerPreview256KiBStalledModemBackpressureCoalescing()
{
    State state;
    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;

    // Simulate stalled C64 Wi-Fi modem: withhold TYPE_PONG while firing 600 charsetUpdated() mutations (> 1.2 MiB)
    contiki.clearRecordedPackets();
    contiki.setAutoPong(false);

    for (int i = 1; i <= 600; ++i) {
        const uint8_t marker = (i == 600)
            ? static_cast<uint8_t>(0x99U)
            : static_cast<uint8_t>(static_cast<unsigned int>(i) & 0x7FU);
        state.setCharsetBytes(&marker, 1U);
        emit state.charsetUpdated();

        QVERIFY2(
            preview.queuedBytes() <= ServerPreview::kMaxBackpressureBytes,
            qPrintable(QStringLiteral("Backpressure cap exceeded at iter %1: %2 bytes")
                    .arg(i)
                    .arg(preview.queuedBytes())));
    }

    QVERIFY(preview.isFullSyncPending());
    QVERIFY(preview.isAwaitingPong());
    QVERIFY(preview.queuedBytes() <= ServerPreview::kMaxBackpressureBytes);

    // Clear initial stalled packet #1 so we observe ONLY the coalesced full sync sent after PONG recovery!
    contiki.clearRecordedPackets();
    contiki.setAutoPong(true);

    QTRY_VERIFY(!preview.isAwaitingPong() && !preview.isFullSyncPending() && preview.queuedBytes() == 0U);
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool sawCoalescedSentinel0x99 = false;
    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && pkt.addrOrIdx == 0U
            && pkt.count == 128U
            && !pkt.payload.isEmpty()
            && static_cast<uint8_t>(pkt.payload.at(0)) == 0x99U) {
            sawCoalescedSentinel0x99 = true;
        }
    }
    QVERIFY(sawCoalescedSentinel0x99);

    // Disconnect and reconnect to confirm clean state reset and zero memory leaks under ASan
    QSignalSpy disconnectedSpy(&preview, &ServerPreview::previewDisconnected);
    preview.disconnectPreview();
    QTRY_COMPARE(disconnectedSpy.count(), 1);
    QCOMPARE(preview.queuedBytes(), 0U);
    QVERIFY(!preview.isFullSyncPending());
}

void TestClipboardAndNetwork::testServerPreviewEcmSafeModeTransitionsAndD024Pokes()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setPenColorDirect(State::PEN_BACKGROUND, 1U);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 5U);
    state.setPenColorDirect(State::PEN_BACKGROUND3, 7U);

    State::CharsetBuffer customCharset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < customCharset.size(); ++i) {
        customCharset[i] = static_cast<uint8_t>((i * 13U + 3U) & 0xFFU);
    }
    state.setCharsetBytes(customCharset.data(), customCharset.size());

    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    // Initial ECM sync must transmit only 64 chars (512 bytes) and poke $D024, $D016=0x08 before $D011=0x5B.
    int setCharsCount = 0;
    bool saw64CharSync = false;
    bool sawD024Poke = false;
    int idxD016Initial = -1;
    int idxD011Initial = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& pkt = contiki.packets()[i];
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHARS)) {
            ++setCharsCount;
            if (pkt.addrOrIdx == 0U && pkt.count == 64U) {
                saw64CharSync = true;
                QCOMPARE(pkt.payload.size(), 512);
                QCOMPARE(
                    std::memcmp(pkt.payload.constData(), customCharset.data(), 512U),
                    0);
            }
        } else if (pkt.type == static_cast<uint8_t>(TYPE_POKE)) {
            if (pkt.addrOrIdx == 0xD024U && pkt.valueOrToken == 7U) {
                sawD024Poke = true;
            } else if (pkt.addrOrIdx == 0xD016U && pkt.valueOrToken == 0x08U) {
                idxD016Initial = static_cast<int>(i);
            } else if (pkt.addrOrIdx == 0xD011U && pkt.valueOrToken == 0x5BU) {
                idxD011Initial = static_cast<int>(i);
            }
        }
    }
    QCOMPARE(setCharsCount, 1);
    QVERIFY(saw64CharSync);
    QVERIFY(sawD024Poke);
    QVERIFY(idxD016Initial >= 0);
    QVERIFY(idxD011Initial > idxD016Initial);

    // Transition ECM -> MULTICOLOR: $D011=0x1B must arrive strictly before $D016=0x18 (zero duplicates).
    contiki.clearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));

    int d011Count = 0;
    int d016Count = 0;
    int idxD011 = -1;
    int idxD016 = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& pkt = contiki.packets()[i];
        if (pkt.type == static_cast<uint8_t>(TYPE_POKE) && pkt.addrOrIdx == 0xD011U) {
            ++d011Count;
            QCOMPARE(pkt.valueOrToken, static_cast<uint8_t>(0x1BU));
            idxD011 = static_cast<int>(i);
        } else if (pkt.type == static_cast<uint8_t>(TYPE_POKE) && pkt.addrOrIdx == 0xD016U) {
            ++d016Count;
            QCOMPARE(pkt.valueOrToken, static_cast<uint8_t>(0x18U));
            idxD016 = static_cast<int>(i);
        }
    }
    QCOMPARE(d011Count, 1);
    QCOMPARE(d016Count, 1);
    QVERIFY(idxD011 >= 0);
    QVERIFY(idxD016 > idxD011);

    // Transition MULTICOLOR -> ECM: $D016=0x08 must arrive strictly before $D011=0x5B (zero duplicates).
    contiki.clearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));

    d011Count = 0;
    d016Count = 0;
    idxD011 = -1;
    idxD016 = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& pkt = contiki.packets()[i];
        if (pkt.type == static_cast<uint8_t>(TYPE_POKE) && pkt.addrOrIdx == 0xD016U) {
            ++d016Count;
            QCOMPARE(pkt.valueOrToken, static_cast<uint8_t>(0x08U));
            idxD016 = static_cast<int>(i);
        } else if (pkt.type == static_cast<uint8_t>(TYPE_POKE) && pkt.addrOrIdx == 0xD011U) {
            ++d011Count;
            QCOMPARE(pkt.valueOrToken, static_cast<uint8_t>(0x5BU));
            idxD011 = static_cast<int>(i);
        }
    }
    QCOMPARE(d016Count, 1);
    QCOMPARE(d011Count, 1);
    QVERIFY(idxD016 >= 0);
    QVERIFY(idxD011 > idxD016);

    // Color RAM bit-3 crossing (< 8 -> >= 8) in Multicolor mode must NOT emit spurious $D011/$D016 pokes.
    contiki.clearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    state.setTileColorDirect(0, 3U);
    contiki.clearRecordedPackets();
    state.setColorForPen(State::PEN_FOREGROUND, 12, 0);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    QVERIFY(!contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U));
    QVERIFY(!contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));

    // Live PEN_BACKGROUND3 ($D024) poke.
    contiki.clearRecordedPackets();
    state.setColorForPen(State::PEN_BACKGROUND3, 13);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD024U));

    bool sawD024Update = false;
    const QByteArray expectedPokeD024("\x05\x24\xD0\x0D", 4);
    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_POKE) && pkt.addrOrIdx == 0xD024U) {
            QCOMPARE(pkt.valueOrToken, static_cast<uint8_t>(13U));
            QCOMPARE(pkt.rawFrame, expectedPokeD024);
            sawD024Update = true;
        }
    }
    QVERIFY(sawD024Update);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testServerPreviewEcmTileUpdatedDedupAndBytesUpdatedClamping()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (int g = 0; g < State::ECM_CHAR_COUNT; ++g) {
        std::fill_n(charset.data() + static_cast<size_t>(g) * 8U, 8U, static_cast<uint8_t>(g + 0x10));
    }
    state.setCharsetBytes(charset.data(), charset.size());

    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;

    // (1) Single aliased tileUpdated(65) emits TYPE_SET_CHAR for glyph 1 (65 & 0x3F), never 65.
    contiki.clearRecordedPackets();
    preview.tileUpdated(65);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 1U));
    QVERIFY(!contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 65U));
    {
        int setCharCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++setCharCount;
                QCOMPARE(pkt.addrOrIdx, static_cast<uint16_t>(1U));
                QCOMPARE(
                    std::memcmp(pkt.payload.constData(), state.getCharAtIndex(1), 8U),
                    0);
            }
        }
        QCOMPARE(setCharCount, 1);
    }

    // (2) Bank-crossing 3x3 tile 7 (logical chars 63..71 -> physical glyphs {63, 0..7}).
    state.setTileProperties(State::TileProperties { QSize(3, 3), 1 });
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    contiki.clearRecordedPackets();

    preview.tileUpdated(7);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 7U));
    {
        std::set<uint16_t> emittedChars;
        int setCharCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++setCharCount;
                QVERIFY(pkt.addrOrIdx < static_cast<uint16_t>(State::ECM_CHAR_COUNT));
                emittedChars.insert(pkt.addrOrIdx);
            }
        }
        const std::set<uint16_t> expectedChars { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 63U };
        QCOMPARE(setCharCount, 9);
        QCOMPARE(emittedChars, expectedChars);
    }

    // (3) Self-aliased 2x2 interleaved=64 tile 0 (0, 64, 128, 192 -> all glyph 0): deduplicated to 1 packet.
    state.setTileProperties(State::TileProperties { QSize(2, 2), 64 });
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    contiki.clearRecordedPackets();

    preview.tileUpdated(0);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        int setCharCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++setCharCount;
                QCOMPARE(pkt.addrOrIdx, static_cast<uint16_t>(0U));
            }
        }
        QCOMPARE(setCharCount, 1);
    }

    // (4) bytesUpdated(pos, count) clamps at 512 (ECM_CHAR_BUFFER_SIZE) and early-returns for pos >= 512.
    contiki.clearRecordedPackets();
    preview.bytesUpdated(510, 8);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 63U));
    {
        int setCharsCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHARS)) {
                ++setCharsCount;
                QCOMPARE(pkt.addrOrIdx, static_cast<uint16_t>(63U));
                QCOMPARE(pkt.count, static_cast<uint16_t>(1U));
            }
        }
        QCOMPARE(setCharsCount, 1);
    }

    contiki.clearRecordedPackets();
    preview.bytesUpdated(512, 8);
    preview.bytesUpdated(600, 16);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    // Only the two PEN_BACKGROUND fence pokes ($D020/$D021) arrived; zero SET_CHAR(S).
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(2U));
    QCOMPARE(contiki.packets()[0].type, static_cast<uint8_t>(TYPE_POKE));
    QCOMPARE(contiki.packets()[1].type, static_cast<uint8_t>(TYPE_POKE));

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testAutoUpdaterOfflineHttpsSchemeEnforcement()
{
    const QUrl defaultUrl(QString::fromLatin1(AutoUpdater::kDefaultManifestUrl));
    QVERIFY(defaultUrl.isValid());
    QCOMPARE(defaultUrl.scheme(), QStringLiteral("https"));
    QCOMPARE(
        defaultUrl.toString(),
        QStringLiteral("https://ricardoquesada.github.io/vchar64/LATEST_VERSION.txt"));
    QVERIFY(AutoUpdater::isStrictHttpsUrl(defaultUrl));

    AutoUpdater updater;
    QSignalSpy availableSpy(&updater, &AutoUpdater::updateAvailable);
    QSignalSpy upToDateSpy(&updater, &AutoUpdater::upToDate);
    QSignalSpy failedSpy(&updater, &AutoUpdater::checkFailed);

    const std::array<QUrl, 3> rejectedUrls {
        QUrl(QStringLiteral("http://127.0.0.1:9/LATEST_VERSION.txt")),
        QUrl(QStringLiteral("file:///etc/passwd")),
        QUrl(QStringLiteral("ftp://example.com/LATEST_VERSION.txt")),
    };

    int expectedFailures = 0;
    for (const QUrl& badUrl : rejectedUrls) {
        QVERIFY(!AutoUpdater::isStrictHttpsUrl(badUrl));
        updater.checkUpdate(badUrl);
        ++expectedFailures;
        QCOMPARE(failedSpy.count(), expectedFailures);
        QCOMPARE(availableSpy.count(), 0);
        QCOMPARE(upToDateSpy.count(), 0);
    }
}

void TestClipboardAndNetwork::testAutoUpdaterOffline64KiBStreamingCap()
{
    AutoUpdater updater;
    updater.setCurrentVersion(QStringLiteral("1.0.0"));

    QSignalSpy availableSpy(&updater, &AutoUpdater::updateAvailable);
    QSignalSpy failedSpy(&updater, &AutoUpdater::checkFailed);

    const QByteArray chunk32KiB(32 * 1024, 'A');
    const QByteArray chunk1Byte(1, 'B');

    updater.beginStreamingCheck();
    QVERIFY(updater.isInProgress());

    // 32 KiB + 32 KiB == 65,536 bytes (exact 64 KiB cap): still accepted
    QVERIFY(updater.ingestResponseChunk(chunk32KiB));
    QCOMPARE(updater.bufferedResponseBytes(), 32 * 1024);
    QVERIFY(updater.ingestResponseChunk(chunk32KiB));
    QCOMPARE(updater.bufferedResponseBytes(), 64 * 1024);
    QCOMPARE(failedSpy.count(), 0);

    // + 1 byte == 65,537 bytes (> 64 KiB): immediately aborts, clears buffer, emits checkFailed!
    QVERIFY(!updater.ingestResponseChunk(chunk1Byte));
    QVERIFY(!updater.isInProgress());
    QCOMPARE(updater.bufferedResponseBytes(), 0);
    QCOMPARE(failedSpy.count(), 1);
    QCOMPARE(availableSpy.count(), 0);
}

void TestClipboardAndNetwork::testAutoUpdaterHtmlSanitizationStrictHttpsUrlAndSignals()
{
    AutoUpdater updater;
    updater.setCurrentVersion(QStringLiteral("1.0.0"));

    // (A) Newer version 1.2.0 with HTTPS release URL and HTML changelog containing <script>
    {
        QSignalSpy availableSpy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy upToDateSpy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failedSpy(&updater, &AutoUpdater::checkFailed);

        const QByteArray manifestA = QByteArrayLiteral(
            "stable_version: 1.2.0\n"
            "stable_url: https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0\n"
            "changes:\n"
            "<ul>\n"
            "<li>[NEW] Fast <b>Atlas</b></li>\n"
            "<li>[FIX] CTM5 bounds</li>\n"
            "</ul>\n"
            "<script>evil()</script>\n");

        updater.processManifestPayload(manifestA);

        QCOMPARE(availableSpy.count(), 1);
        QCOMPARE(upToDateSpy.count(), 0);
        QCOMPARE(failedSpy.count(), 0);

        const auto info = availableSpy.at(0).at(0).value<UpdateInfo>();
        QCOMPARE(info.version, QStringLiteral("1.2.0"));
        QCOMPARE(
            info.httpsDownloadUrl,
            QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0")));
        QCOMPARE(
            info.plainTextChanges,
            QStringLiteral("- [NEW] Fast Atlas\n- [FIX] CTM5 bounds"));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<ul>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<li>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<b>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<script"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("evil"), Qt::CaseInsensitive));
    }

    // (B) Equal (1.0.0) and older (0.9.5) versions emit upToDate() and zero updateAvailable
    for (const QByteArray& ver : { QByteArrayLiteral("1.0.0"), QByteArrayLiteral("0.9.5") }) {
        QSignalSpy availableSpy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy upToDateSpy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failedSpy(&updater, &AutoUpdater::checkFailed);

        const QByteArray manifestB = QByteArrayLiteral("stable_version: ") + ver
            + QByteArrayLiteral("\nstable_url: https://github.com/ricardoquesada/vchar64/releases\nchanges:\nNone\n");
        updater.processManifestPayload(manifestB);

        QCOMPARE(upToDateSpy.count(), 1);
        QCOMPARE(availableSpy.count(), 0);
        QCOMPARE(failedSpy.count(), 0);
    }

    // (C) Unsafe stable_url schemes/paths are strictly rejected (never emitting updateAvailable)
    const std::array<QByteArray, 4> unsafeUrls {
        QByteArrayLiteral("http://evil.com/v.exe"),
        QByteArrayLiteral("file:///Applications/Calculator.app"),
        QByteArrayLiteral("javascript:alert(1)"),
        QByteArrayLiteral("/tmp/local_binary"),
    };

    for (const QByteArray& unsafeUrl : unsafeUrls) {
        QVERIFY(!AutoUpdater::isStrictHttpsUrl(QUrl(QString::fromUtf8(unsafeUrl), QUrl::StrictMode)));

        QSignalSpy availableSpy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy upToDateSpy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failedSpy(&updater, &AutoUpdater::checkFailed);

        const QByteArray manifestC = QByteArrayLiteral("stable_version: 1.2.0\nstable_url: ")
            + unsafeUrl
            + QByteArrayLiteral("\nchanges:\n<li>Update</li>\n");
        updater.processManifestPayload(manifestC);

        QCOMPARE(availableSpy.count(), 0);
        QCOMPARE(upToDateSpy.count(), 0);
        QCOMPARE(failedSpy.count(), 1);
    }
}

void TestClipboardAndNetwork::testClipboardCodecEcmBankMirroring()
{
    State ecmState;
    ecmState.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(ecmState.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));

    // Seed physical glyphs 0..63 with distinct patterns while keeping bytes 512..2047 zeroed.
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (int g = 0; g < State::ECM_CHAR_COUNT; ++g) {
        std::fill_n(charset.data() + static_cast<size_t>(g) * 8U, 8U, static_cast<uint8_t>(g + 1));
    }
    std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0x11U });
    std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0x55U });
    std::fill_n(charset.data() + 63U * 8U, 8U, uint8_t { 0x3FU });
    ecmState.setCharsetBytes(charset.data(), charset.size());
    ecmState.setTileColorDirect(69, 14U);
    ecmState.setTileColorDirect(193, 10U);

    // 1. CHARS selection from bank 1 (offset 69 -> physical glyph 5).
    {
        State::CopyRange charRange { };
        charRange.type = State::CopyRange::CHARS;
        charRange.offset = 69;
        charRange.blockSize = 1;
        charRange.skip = 0;
        charRange.count = 1;
        charRange.sourceRowWidth = 16;
        charRange.tileProperties = ecmState.tileProperties();

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecmState, charRange);
        const QByteArray wire = ClipboardCodec::serialize(encoded);
        const auto decodedRes = ClipboardCodec::deserialize(wire);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
        const ClipboardPayload& decoded = decodedRes.value();

        // All 256 slots must mirror physical glyphs 0..63 across all 4 banks.
        for (int c = 0; c < 256; ++c) {
            const int phys = c & 0x3F;
            for (size_t row = 0; row < 8U; ++row) {
                QCOMPARE(
                    decoded.charset[static_cast<size_t>(c) * 8U + row],
                    ecmState.charset()[static_cast<size_t>(phys) * 8U + row]);
            }
        }
        for (int bankSlot : { 5, 69, 133, 197 }) {
            QCOMPARE(decoded.charset[static_cast<size_t>(bankSlot) * 8U], uint8_t { 0x55U });
        }

        // Paste into Hi-Res at char 69 -> copies valid glyph 5 bytes (0x55) instead of zeros.
        State hiresTarget;
        hiresTarget.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        hiresTarget.paste(69, decoded);
        for (size_t row = 0; row < 8U; ++row) {
            QCOMPARE(hiresTarget.charset()[69U * 8U + row], uint8_t { 0x55U });
        }
        QCOMPARE(hiresTarget.tileColors()[69], uint8_t { 14U });

        // Paste into ECM at char 133 -> writes physical glyph 5 (133 & 0x3F) cleanly.
        State ecmTarget;
        ecmTarget.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        ecmTarget.paste(133, decoded);
        for (size_t row = 0; row < 8U; ++row) {
            QCOMPARE(ecmTarget.charset()[5U * 8U + row], uint8_t { 0x55U });
            QCOMPARE(ecmTarget.charset()[133U * 8U + row], uint8_t { 0x00U });
        }
        QCOMPARE(ecmTarget.tileColors()[133], uint8_t { 14U });
    }

    // 2. TILES selection from bank 3 (tile 193 -> physical glyph 1).
    {
        State::CopyRange tileRange { };
        tileRange.type = State::CopyRange::TILES;
        tileRange.offset = 193;
        tileRange.blockSize = 1;
        tileRange.skip = 0;
        tileRange.count = 1;
        tileRange.sourceRowWidth = 16;
        tileRange.tileProperties = ecmState.tileProperties();

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecmState, tileRange);
        for (int bankSlot : { 1, 65, 129, 193 }) {
            QCOMPARE(encoded.charset[static_cast<size_t>(bankSlot) * 8U], uint8_t { 0x11U });
        }
    }

    // 3. MAP selection preserves bank bits (7..6) intact.
    {
        State::MapBuffer mapCells(40U * 25U, 0x20U);
        mapCells[0] = 0x41U; // bank 1, glyph 1
        mapCells[1] = 0x85U; // bank 2, glyph 5
        mapCells[2] = 0xFFU; // bank 3, glyph 63
        QVERIFY(ecmState.replaceMap(QSize(40, 25), mapCells));

        State::CopyRange mapRange { };
        mapRange.type = State::CopyRange::MAP;
        mapRange.offset = 0;
        mapRange.blockSize = 3;
        mapRange.skip = 37;
        mapRange.count = 1;
        mapRange.sourceRowWidth = 40;

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecmState, mapRange);
        QCOMPARE(encoded.mapCells.size(), static_cast<size_t>(3));
        QCOMPARE(encoded.mapCells[0], uint16_t { 0x41U });
        QCOMPARE(encoded.mapCells[1], uint16_t { 0x85U });
        QCOMPARE(encoded.mapCells[2], uint16_t { 0xFFU });
    }
}

void TestClipboardAndNetwork::testClipboardCodecCrossMapCopyPaste()
{
    State state(QString(), QSize(10, 6));
    State::MapBuffer map0(60U, 0U);
    for (size_t i = 0; i < 60U; ++i) {
        map0[i] = static_cast<uint16_t>(0x10U + i);
    }
    const State::MapBuffer map1(60U, 0xAAU);
    QVERIFY(state.replaceMaps(QSize(10, 6), { map0, map1 }));
    state.clearUndoStack();

    State::CopyRange sel { };
    sel.type = State::CopyRange::MAP;
    sel.offset = 1 * 10 + 2; // (2, 1) on Map 0
    sel.blockSize = 3;
    sel.skip = 7;
    sel.count = 2;
    sel.sourceRowWidth = 10;

    const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(state, sel);
    const QByteArray wire = ClipboardCodec::serialize(encoded);
    const auto decodedRes = ClipboardCodec::deserialize(wire);
    QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
    const ClipboardPayload& decoded = decodedRes.value();

    // Switch to Map 1 and paste at (4, 2) -> offset 24.
    state.setMapIndex(1);
    state.paste(4 + 2 * 10, decoded);

    // Map 0 untouched; Map 1 updated only in (4..6, 2..3).
    QCOMPARE(state.mapAt(0), map0);
    for (int y = 0; y < 6; ++y) {
        for (int x = 0; x < 10; ++x) {
            const uint16_t actual = state.mapAt(1)[static_cast<size_t>(y * 10 + x)];
            if (x >= 4 && x <= 6 && y >= 2 && y <= 3) {
                const int srcX = (x - 4) + 2;
                const int srcY = (y - 2) + 1;
                QCOMPARE(actual, map0[static_cast<size_t>(srcY * 10 + srcX)]);
            } else {
                QCOMPARE(actual, static_cast<uint16_t>(0xAAU));
            }
        }
    }

    // Undo restores Map 1 to all 0xAA and keeps _mapIndex == 1.
    state.undo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(1), map1);

    // Switch to Map 0 and redo -> switches _mapIndex back to 1 and re-applies paste.
    state.setMapIndex(0);
    state.redo();
    QCOMPARE(state.getMapIndex(), 1);
    QCOMPARE(state.mapAt(0), map0);
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(4, 2)), static_cast<int>(map0[12]));
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(6, 3)), static_cast<int>(map0[24]));
    QCOMPARE(state.getTileIndexFromMap(1, QPoint(3, 2)), static_cast<int>(0xAAU));
}

void TestClipboardAndNetwork::testClipboardCodecV4ArbitraryTilesAnd16BitMapRoundTrip()
{
    QCOMPARE(ClipboardCodec::kFormatVersion, 5U);

    // 1. v4 TILES (300 2x2 Arbitrary tiles) round-trip.
    {
        ClipboardPayload tilesPayload;
        tilesPayload.type = State::CopyRange::TILES;
        tilesPayload.offset = 0;
        tilesPayload.blockSize = 300;
        tilesPayload.skip = 0;
        tilesPayload.count = 1;
        tilesPayload.sourceRowWidth = 300;
        tilesPayload.tileProperties = State::TileProperties {
            QSize(2, 2),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            300
        };
        for (size_t i = 0U; i < tilesPayload.charset.size(); ++i) {
            tilesPayload.charset[i] = static_cast<uint8_t>((i * 13U + 5U) & 0xFFU);
        }
        tilesPayload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t t = 0U; t < 300U; ++t) {
            tilesPayload.tileColors[t] = static_cast<uint8_t>((t * 7U + 1U) & 0x0FU);
        }
        tilesPayload.tileTable.resize(300U * 4U);
        for (size_t i = 0U; i < tilesPayload.tileTable.size(); ++i) {
            tilesPayload.tileTable[i] = static_cast<uint8_t>((i * 3U + 2U) & 0xFFU);
        }

        const QByteArray wire = ClipboardCodec::serialize(tilesPayload);
        const auto decodedRes = ClipboardCodec::deserialize(wire);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
        const ClipboardPayload& decoded = decodedRes.value();
        QCOMPARE(decoded.type, State::CopyRange::TILES);
        QCOMPARE(decoded.tileProperties, tilesPayload.tileProperties);
        QCOMPARE(decoded.tileProperties.tileCount, 300);
        QCOMPARE(decoded.tileTable, tilesPayload.tileTable);
        QCOMPARE(decoded.tileColors, tilesPayload.tileColors);
        QCOMPARE(decoded.charset, tilesPayload.charset);
    }

    // 2. v4 MAP (16-bit 300..1023 + PER_CHAR colors) & non-tile Arbitrary selection safety.
    {
        State state(QString(), QSize(4, 3));
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1024 }));
        State::MapBuffer mapTiles = {
            299U, 300U, 450U, 0U,
            500U, 1023U, 1U, 2U,
            3U, 4U, 5U, 6U
        };
        State::ColorMapBuffer mapColors = {
            1U, 2U, 14U, 15U,
            7U, 9U, 3U, 4U,
            5U, 6U, 8U, 10U
        };
        QVERIFY(state.replaceMap(QSize(4, 3), mapTiles, mapColors));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

        State::CopyRange mapSel { };
        mapSel.type = State::CopyRange::MAP;
        mapSel.offset = 0;
        mapSel.blockSize = 3;
        mapSel.skip = 1;
        mapSel.count = 2;
        mapSel.sourceRowWidth = 4;

        const ClipboardPayload mapPayload = ClipboardCodec::fromStateSelection(state, mapSel);
        QCOMPARE(mapPayload.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(mapPayload.tileProperties.tileCount, 0);

        const QByteArray mapWire = ClipboardCodec::serialize(mapPayload);
        const auto decodedMapRes = ClipboardCodec::deserialize(mapWire);
        QVERIFY2(decodedMapRes.isOk(), qPrintable(decodedMapRes.errorMessage()));
        const ClipboardPayload& decodedMap = decodedMapRes.value();
        QCOMPARE(decodedMap.mapCells, (State::MapBuffer { 299U, 300U, 450U, 500U, 1023U, 1U }));
        QCOMPARE(decodedMap.mapColors, (State::ColorMapBuffer { 1U, 2U, 14U, 7U, 9U, 3U }));

        // Also confirm CHARS selection from Arbitrary state normalizes layoutMode=0, tileCount=0.
        State::CopyRange charSel { };
        charSel.type = State::CopyRange::CHARS;
        charSel.offset = 0;
        charSel.blockSize = 4;
        charSel.skip = 28;
        charSel.count = 2;
        charSel.sourceRowWidth = 32;
        const ClipboardPayload charsPayload = ClipboardCodec::fromStateSelection(state, charSel);
        QCOMPARE(charsPayload.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(charsPayload.tileProperties.tileCount, 0);
        const auto decodedCharsRes = ClipboardCodec::deserialize(ClipboardCodec::serialize(charsPayload));
        QVERIFY2(decodedCharsRes.isOk(), qPrintable(decodedCharsRes.errorMessage()));
    }

    // 3. v4 adversarial rejections.
    {
        // Truncated below 60-byte header
        QByteArray shortV4 = buildRawClipEnvelopeV4(
            kClipMagic, 4U, 0, 0, 1, 0, 1, 32, 1, 1, 1, 0U, 0U, QByteArray { });
        QCOMPARE(shortV4.size(), static_cast<qsizetype>(56));
        QVERIFY(!ClipboardCodec::deserialize(shortV4).isOk());

        // Odd byte_count on v4 MAP
        QByteArray oddMapBody;
        QDataStream ms(&oddMapBody, QIODevice::WriteOnly);
        ms.setByteOrder(QDataStream::LittleEndian);
        ms.setVersion(QDataStream::Qt_6_0);
        ms << static_cast<quint32>(3U);
        oddMapBody.append(QByteArray(3, '\x01'));
        ms << static_cast<quint32>(0U);
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 2, 0, 1, 0, 1, 1, 1, 1, 1, 0U, 0U, oddMapBody))
                .isOk());

        // layoutMode > 1
        QByteArray tilesBody;
        QDataStream ts(&tilesBody, QIODevice::WriteOnly);
        ts.setByteOrder(QDataStream::LittleEndian);
        ts.setVersion(QDataStream::Qt_6_0);
        ts << static_cast<quint32>(State::CHAR_BUFFER_SIZE + 256);
        tilesBody.append(QByteArray(State::CHAR_BUFFER_SIZE + 256, '\x00'));
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 2U, 1U, tilesBody))
                .isOk());

        // Arbitrary TILES with tileCount == 0 or tileCount == 1,025
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1U, 0U, tilesBody))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1U, 1025U, tilesBody))
                .isOk());

        // Truncated tileTable (Arbitrary 2x2, tileCount=2 requires 2048 + 2 + 8 = 2058, give 2050)
        QByteArray truncTableBody;
        QDataStream tts(&truncTableBody, QIODevice::WriteOnly);
        tts.setByteOrder(QDataStream::LittleEndian);
        tts.setVersion(QDataStream::Qt_6_0);
        tts << static_cast<quint32>(State::CHAR_BUFFER_SIZE + 2 + 8);
        truncTableBody.append(QByteArray(State::CHAR_BUFFER_SIZE + 2, '\x00'));
        QVERIFY(!ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 2, 2, 1, 1U, 2U, truncTableBody))
                .isOk());

        // Multi-row TILES overrun (count=2, skip=15, tileCount=4 -> span exceeds tileCount)
        QByteArray fourTileBody;
        QDataStream fts(&fourTileBody, QIODevice::WriteOnly);
        fts.setByteOrder(QDataStream::LittleEndian);
        fts.setVersion(QDataStream::Qt_6_0);
        const quint32 fourTileBytes = static_cast<quint32>(State::CHAR_BUFFER_SIZE + 4 + 4 * 2 * 2);
        fts << fourTileBytes;
        fourTileBody.append(QByteArray(static_cast<int>(fourTileBytes), '\x00'));
        const auto multiRowOverrun = ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 15, 2, 16, 2, 2, 1, 1U, 4U, fourTileBody));
        QVERIFY(!multiRowOverrun.isOk());
        QCOMPARE(multiRowOverrun.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

        // Abusive single-row skip (> State::kMaxArbitraryTiles)
        const auto abusiveSkip = ClipboardCodec::deserialize(
            buildRawClipEnvelopeV4(
                kClipMagic,
                4U,
                1,
                0,
                1,
                State::kMaxArbitraryTiles + 1,
                1,
                State::kMaxArbitraryTiles + 2,
                2,
                2,
                1,
                1U,
                4U,
                fourTileBody));
        QVERIFY(!abusiveSkip.isOk());
        QCOMPARE(abusiveSkip.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 4. TilesetWidget-style single-row TILES copy/paste when tileCount < _tileColumns
    //    (e.g., 4 2x2 tiles -> _tileColumns=16, offset=0, blockSize=1, count=1, skip=15).
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        state.resetCharsetBuffer();
        State::CharsetBuffer seededCharset = State::makeDefaultCharsetBuffer();
        seededCharset[10U * 8U] = 0xAAU;
        seededCharset[11U * 8U] = 0xBBU;
        seededCharset[12U * 8U] = 0xCCU;
        seededCharset[13U * 8U] = 0xDDU;
        state.setCharsetBytes(seededCharset.data(), seededCharset.size());
        state.setTileCharIndex(0, 0, 0, 10, false);
        state.setTileCharIndex(0, 1, 0, 11, false);
        state.setTileCharIndex(0, 0, 1, 12, false);
        state.setTileCharIndex(0, 1, 1, 13, false);
        state.setTileColorDirect(0, 7U);
        state.clearUndoStack();

        State::CopyRange sel { };
        sel.type = State::CopyRange::TILES;
        sel.offset = 0;
        sel.blockSize = 1;
        sel.skip = 15;
        sel.count = 1;
        sel.sourceRowWidth = 16;
        sel.tileProperties = state.getTileProperties();

        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(state, sel);
        const QByteArray wire = ClipboardCodec::serialize(payload);
        const auto decodedRes = ClipboardCodec::deserialize(wire);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));

        const ClipboardPayload& decoded = decodedRes.value();
        QCOMPARE(decoded.offset, 0);
        QCOMPARE(decoded.blockSize, 1);
        QCOMPARE(decoded.skip, 15);
        QCOMPARE(decoded.count, 1);
        QCOMPARE(decoded.tileProperties.tileCount, 4);

        state.paste(2, decoded);
        QCOMPARE(state.getTileCharIndex(2, 0, 0), 10);
        QCOMPARE(state.getTileCharIndex(2, 1, 0), 11);
        QCOMPARE(state.getTileCharIndex(2, 0, 1), 12);
        QCOMPARE(state.getTileCharIndex(2, 1, 1), 13);
        QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(7U));
    }
}

void TestClipboardAndNetwork::testPasteLegacyCharOffsetVsExplicitTileIndexPayload()
{
    // 1. Legacy 4-arg paste(charIndex, CopyRange::TILES, ...) parity on 3x3 Formulaic tile 7 (char 63).
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(3, 3), 1 }));
        state.resetCharsetBuffer();
        state.clearUndoStack();

        ClipboardPayload tilePayload { };
        tilePayload.type = State::CopyRange::TILES;
        tilePayload.offset = 0;
        tilePayload.blockSize = 1;
        tilePayload.skip = 0;
        tilePayload.count = 1;
        tilePayload.sourceRowWidth = 1;
        tilePayload.tileProperties = State::TileProperties { QSize(3, 3), 1 };
        tilePayload.charset = State::makeDefaultCharsetBuffer();
        tilePayload.charset[0 * 8] = 0xAAU; // src tile 0 char 0
        tilePayload.charset[8 * 8] = 0x55U; // src tile 0 char 8
        tilePayload.tileColors = State::makeDefaultTileColorsBuffer();
        tilePayload.tileColors[0] = 0x0DU;

        state.paste(7, tilePayload);
        QCOMPARE(state.charset()[63U * 8U], static_cast<uint8_t>(0xAAU));
        QCOMPARE(state.charset()[71U * 8U], static_cast<uint8_t>(0x55U));
        QCOMPARE(state.tileColors()[7], static_cast<uint8_t>(0x0DU));
    }

    // 2. Arbitrary -> Arbitrary paste(tileIndex, ClipboardPayload) at tile 290.
    {
        State src;
        QVERIFY(src.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        src.resetCharsetBuffer();
        src.setTileCharIndex(5, 0, 0, 10, false);
        src.setTileCharIndex(5, 1, 0, 11, false);
        src.setTileCharIndex(5, 0, 1, 10, false);
        src.setTileCharIndex(5, 1, 1, 12, false);
        src.setTileColorDirect(5, 14U);

        State::CharsetBuffer srcCharset = State::makeDefaultCharsetBuffer();
        srcCharset[10U * 8U] = 0xA1U;
        srcCharset[11U * 8U] = 0xB2U;
        srcCharset[12U * 8U] = 0xC3U;
        srcCharset[99U * 8U] = 0xFFU;
        src.setCharsetBytes(srcCharset.data(), srcCharset.size());

        State::CopyRange sel { };
        sel.type = State::CopyRange::TILES;
        sel.offset = 5;
        sel.blockSize = 1;
        sel.skip = 0;
        sel.count = 1;
        sel.sourceRowWidth = 1;
        sel.tileProperties = src.getTileProperties();
        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(src, sel);

        State dst;
        QVERIFY(dst.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        State::CharsetBuffer dstSeed(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0x55U });
        dst.setCharsetBytes(dstSeed.data(), dstSeed.size());
        dst.setTileCharIndex(290, 0, 0, 1, false);
        dst.setTileColorDirect(290, 3U);
        dst.clearUndoStack();

        const auto beforeTable = dst.tileTable();
        const auto beforeColors = dst.tileColors();
        const auto beforeCharset = dst.charset();

        dst.paste(290, payload);
        QCOMPARE(dst.getTileCharIndex(290, 0, 0), 10);
        QCOMPARE(dst.getTileCharIndex(290, 1, 0), 11);
        QCOMPARE(dst.getTileCharIndex(290, 0, 1), 10);
        QCOMPARE(dst.getTileCharIndex(290, 1, 1), 12);
        QCOMPARE(dst.tileColors()[290], static_cast<uint8_t>(14U));
        QCOMPARE(dst.charset()[10U * 8U], static_cast<uint8_t>(0xA1U));
        QCOMPARE(dst.charset()[11U * 8U], static_cast<uint8_t>(0xB2U));
        QCOMPARE(dst.charset()[12U * 8U], static_cast<uint8_t>(0xC3U));
        QCOMPARE(dst.charset()[99U * 8U], static_cast<uint8_t>(0x55U));

        dst.undo();
        QCOMPARE(dst.tileTable(), beforeTable);
        QCOMPARE(dst.tileColors(), beforeColors);
        QCOMPARE(dst.charset(), beforeCharset);

        dst.redo();
        QCOMPARE(dst.getTileCharIndex(290, 0, 0), 10);
        QCOMPARE(dst.getTileCharIndex(290, 1, 1), 12);
        QCOMPARE(dst.tileColors()[290], static_cast<uint8_t>(14U));
    }

    // 3. Cross-mode paste: Formulaic -> Arbitrary and Arbitrary -> Formulaic.
    {
        State formulaSrc;
        QVERIFY(formulaSrc.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        State::CharsetBuffer fCharset = State::makeDefaultCharsetBuffer();
        fCharset[4U * 8U] = 0x11U;
        fCharset[5U * 8U] = 0x22U;
        fCharset[6U * 8U] = 0x33U;
        fCharset[7U * 8U] = 0x44U;
        formulaSrc.setCharsetBytes(fCharset.data(), fCharset.size());
        formulaSrc.setTileColorDirect(1, 6U);

        State::CopyRange fSel { };
        fSel.type = State::CopyRange::TILES;
        fSel.offset = 1;
        fSel.blockSize = 1;
        fSel.count = 1;
        fSel.sourceRowWidth = 1;
        fSel.tileProperties = formulaSrc.getTileProperties();
        const ClipboardPayload fPayload = ClipboardCodec::fromStateSelection(formulaSrc, fSel);

        State arbDst;
        QVERIFY(arbDst.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        const int beforeDstChar0 = arbDst.getTileCharIndex(2, 0, 0);
        arbDst.clearUndoStack();
        arbDst.paste(2, fPayload);
        QCOMPARE(arbDst.getTileCharIndex(2, 0, 0), 4);
        QCOMPARE(arbDst.getTileCharIndex(2, 1, 1), 7);
        QCOMPARE(arbDst.charset()[4U * 8U], static_cast<uint8_t>(0x11U));
        QCOMPARE(arbDst.tileColors()[2], static_cast<uint8_t>(6U));
        arbDst.undo();
        QCOMPARE(arbDst.getTileCharIndex(2, 0, 0), beforeDstChar0);

        // Arbitrary -> Formulaic
        State aSrc;
        QVERIFY(aSrc.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        aSrc.setTileCharIndex(0, 0, 0, 20, false);
        aSrc.setTileCharIndex(0, 1, 0, 21, false);
        aSrc.setTileCharIndex(0, 0, 1, 22, false);
        aSrc.setTileCharIndex(0, 1, 1, 23, false);
        aSrc.setTileColorDirect(0, 9U);
        State::CharsetBuffer aCharset = State::makeDefaultCharsetBuffer();
        aCharset[20U * 8U] = 0x99U;
        aCharset[23U * 8U] = 0x77U;
        aSrc.setCharsetBytes(aCharset.data(), aCharset.size());
        State::CopyRange aSel { };
        aSel.type = State::CopyRange::TILES;
        aSel.offset = 0;
        aSel.blockSize = 1;
        aSel.count = 1;
        aSel.sourceRowWidth = 1;
        aSel.tileProperties = aSrc.getTileProperties();
        const ClipboardPayload aPayload = ClipboardCodec::fromStateSelection(aSrc, aSel);

        State formulaDst;
        QVERIFY(formulaDst.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        formulaDst.clearUndoStack();
        formulaDst.paste(3, aPayload);
        QCOMPARE(formulaDst.charset()[12U * 8U], static_cast<uint8_t>(0x99U));
        QCOMPARE(formulaDst.charset()[15U * 8U], static_cast<uint8_t>(0x77U));
        QCOMPARE(formulaDst.tileColors()[3], static_cast<uint8_t>(9U));
        formulaDst.undo();
        QCOMPARE(formulaDst.charset()[12U * 8U], static_cast<uint8_t>(0U));
    }

    // 4. Multi-row (2x2 rectangle, blockSize=2, count=2, skip=14) Arbitrary TILES paste with partial boundary clipping.
    {
        State src;
        QVERIFY(src.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        src.resetCharsetBuffer();

        State::CharsetBuffer srcCharset = State::makeDefaultCharsetBuffer();
        for (uint8_t g = 1U; g <= 16U; ++g) {
            srcCharset[static_cast<size_t>(g) * 8U] = static_cast<uint8_t>(0xA0U + g);
        }
        src.setCharsetBytes(srcCharset.data(), srcCharset.size());

        const std::array<int, 4> copiedTiles = { 0, 1, 16, 17 };
        for (size_t idx = 0U; idx < copiedTiles.size(); ++idx) {
            const int tile = copiedTiles[idx];
            const int baseChar = static_cast<int>(idx) * 4 + 1;
            src.setTileCharIndex(tile, 0, 0, baseChar, false);
            src.setTileCharIndex(tile, 1, 0, baseChar + 1, false);
            src.setTileCharIndex(tile, 0, 1, baseChar + 2, false);
            src.setTileCharIndex(tile, 1, 1, baseChar + 3, false);
            src.setTileColorDirect(tile, static_cast<uint8_t>(idx + 2U));
        }

        State::CopyRange sel { };
        sel.type = State::CopyRange::TILES;
        sel.offset = 0;
        sel.blockSize = 2;
        sel.skip = 14;
        sel.count = 2;
        sel.sourceRowWidth = 16;
        sel.tileProperties = src.getTileProperties();

        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(src, sel);
        const QByteArray wire = ClipboardCodec::serialize(payload);
        const auto decodedRes = ClipboardCodec::deserialize(wire);
        QVERIFY2(decodedRes.isOk(), qPrintable(decodedRes.errorMessage()));
        const ClipboardPayload& decoded = decodedRes.value();

        // Paste at tile 3 in a 20-tile Arbitrary document:
        // Row 0 -> dst tiles 3, 4 (from src 0, 1).
        // Row 1 (+16 stride) -> dst tile 19 (from src 16); dst tile 20 (src 17) is clipped.
        State dst;
        QVERIFY(dst.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 20 }));
        State::CharsetBuffer dstSeed(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0x55U });
        dst.setCharsetBytes(dstSeed.data(), dstSeed.size());
        for (int t = 0; t < 20; ++t) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    dst.setTileCharIndex(t, x, y, 200 + t, false);
                }
            }
            dst.setTileColorDirect(t, 1U);
        }
        dst.clearUndoStack();

        const auto beforeTable = dst.tileTable();
        const auto beforeColors = dst.tileColors();
        const auto beforeCharset = dst.charset();

        dst.paste(3, decoded);

        // Row 0 landed on tiles 3 and 4.
        QCOMPARE(dst.getTileCharIndex(3, 0, 0), 1);
        QCOMPARE(dst.getTileCharIndex(3, 1, 1), 4);
        QCOMPARE(dst.tileColors()[3], static_cast<uint8_t>(2U));
        QCOMPARE(dst.getTileCharIndex(4, 0, 0), 5);
        QCOMPARE(dst.getTileCharIndex(4, 1, 1), 8);
        QCOMPARE(dst.tileColors()[4], static_cast<uint8_t>(3U));

        // Stride-skipped tiles (5..18) remain untouched.
        for (int t = 5; t <= 18; ++t) {
            QCOMPARE(dst.getTileCharIndex(t, 0, 0), 200 + t);
            QCOMPARE(dst.tileColors()[static_cast<size_t>(t)], static_cast<uint8_t>(1U));
        }

        // Row 1 landed on tile 19 (from src 16); src 17 was clipped past maxTiles().
        QCOMPARE(dst.getTileCharIndex(19, 0, 0), 9);
        QCOMPARE(dst.getTileCharIndex(19, 1, 1), 12);
        QCOMPARE(dst.tileColors()[19], static_cast<uint8_t>(4U));

        // Charset glyphs for tiles 0, 1, 16 (chars 1..12) were copied; clipped tile 17 glyphs (13..16) were not.
        for (int g = 1; g <= 12; ++g) {
            QCOMPARE(
                dst.charset()[static_cast<size_t>(g) * 8U],
                static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(g)));
        }
        for (int g = 13; g <= 16; ++g) {
            QCOMPARE(dst.charset()[static_cast<size_t>(g) * 8U], static_cast<uint8_t>(0x55U));
        }

        // Undo/redo restores and reapplies cleanly.
        dst.undo();
        QCOMPARE(dst.tileTable(), beforeTable);
        QCOMPARE(dst.tileColors(), beforeColors);
        QCOMPARE(dst.charset(), beforeCharset);

        dst.redo();
        QCOMPARE(dst.getTileCharIndex(3, 0, 0), 1);
        QCOMPARE(dst.getTileCharIndex(4, 0, 0), 5);
        QCOMPARE(dst.getTileCharIndex(19, 0, 0), 9);
        QCOMPARE(dst.tileColors()[19], static_cast<uint8_t>(4U));
        QCOMPARE(dst.charset()[13U * 8U], static_cast<uint8_t>(0x55U));
    }
}

void TestClipboardAndNetwork::testC64PreviewBuildersArbitraryAndFitGuard()
{
    // 1. 2x2 Arbitrary State with 300 tiles and FOREGROUND_COLOR_PER_TILE.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        for (int t = 0; t < 300; ++t) {
            state.setTileColorDirect(t, static_cast<uint8_t>((t % 15) + 1));
        }
        state.setTileCharIndex(0, 0, 0, 1, false);
        state.setTileCharIndex(0, 1, 0, 2, false);
        state.setTileCharIndex(0, 0, 1, 1, false);
        state.setTileCharIndex(0, 1, 1, 2, false);

        state.setTileCharIndex(9, 0, 0, 0, false);
        state.setTileCharIndex(25, 0, 0, 9, false);
        state.setTileCharIndex(25, 1, 0, 9, false);
        state.setTileCharIndex(25, 0, 1, 9, false);
        state.setTileCharIndex(25, 1, 1, 9, false);

        // Tile 95 is the last 2x2 tile fitting on row 22..23, col 30..31; tile 96 wraps to row 24 and stops.
        state.setTileCharIndex(95, 0, 0, 14, false);
        state.setTileCharIndex(95, 1, 0, 15, false);
        state.setTileCharIndex(95, 0, 1, 16, false);
        state.setTileCharIndex(95, 1, 1, 17, false);

        state.setTileCharIndex(96, 0, 0, 20, false);
        state.setTileCharIndex(96, 1, 0, 21, false);
        state.setTileCharIndex(96, 0, 1, 22, false);
        state.setTileCharIndex(96, 1, 1, 23, false);

        state.setTileCharIndex(299, 0, 0, 30, false);

        const vchar64::C64ScreenBuffer screen = buildC64PreviewScreen(state);
        const vchar64::C64ScreenBuffer colorRam = buildC64PreviewColorRam(state);

        // Rows 0..7: raw charset 0..255 in cols 0..31, 0x20 in cols 32..39.
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 32; ++c) {
                QCOMPARE(screen[static_cast<size_t>(r * 40 + c)], static_cast<uint8_t>(r * 32 + c));
            }
            for (int c = 32; c < 40; ++c) {
                QCOMPARE(screen[static_cast<size_t>(r * 40 + c)], uint8_t { 0x20U });
            }
        }
        // Rows 8..11: blank separator.
        for (size_t idx = 320U; idx < 480U; ++idx) {
            QCOMPARE(screen[idx], uint8_t { 0x20U });
        }

        // Tile 0 at row 12..13, cols 0..1 -> { 1, 2, 1, 2 }.
        QCOMPARE(screen[12U * 40U + 0U], uint8_t { 1U });
        QCOMPARE(screen[12U * 40U + 1U], uint8_t { 2U });
        QCOMPARE(screen[13U * 40U + 0U], uint8_t { 1U });
        QCOMPARE(screen[13U * 40U + 1U], uint8_t { 2U });
        QCOMPARE(colorRam[12U * 40U + 0U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));
        QCOMPARE(colorRam[13U * 40U + 1U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));

        // Tile 25 at row 14..15, cols 18..19 -> { 9, 9, 9, 9 }.
        QCOMPARE(screen[14U * 40U + 18U], uint8_t { 9U });
        QCOMPARE(screen[14U * 40U + 19U], uint8_t { 9U });
        QCOMPARE(screen[15U * 40U + 18U], uint8_t { 9U });
        QCOMPARE(screen[15U * 40U + 19U], uint8_t { 9U });
        QCOMPARE(colorRam[14U * 40U + 18U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));
        QCOMPARE(colorRam[15U * 40U + 19U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));

        // Tile 95 at row 22..23, cols 30..31 -> { 14, 15, 16, 17 }.
        QCOMPARE(screen[22U * 40U + 30U], uint8_t { 14U });
        QCOMPARE(screen[22U * 40U + 31U], uint8_t { 15U });
        QCOMPARE(screen[23U * 40U + 30U], uint8_t { 16U });
        QCOMPARE(screen[23U * 40U + 31U], uint8_t { 17U });
        QCOMPARE(colorRam[22U * 40U + 30U], static_cast<uint8_t>(state.tileColors()[95] & 0x0FU));

        // Charset color region rows 0..7 reflects lowest referencing tile (char 9 -> tile 25).
        QCOMPARE(colorRam[9U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));
        QCOMPARE(colorRam[1U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));

        // Row 24 ([960..1000)) must remain untouched by tile 96+ (all 0x20 / 0x08).
        for (size_t idx = 960U; idx < 1000U; ++idx) {
            QCOMPARE(screen[idx], uint8_t { 0x20U });
            QCOMPARE(colorRam[idx], uint8_t { 0x08U });
        }
        for (size_t idx = 0U; idx < 1000U; ++idx) {
            QVERIFY(colorRam[idx] <= uint8_t { 0x0FU });
        }
    }

    // 2. 1x1 Arbitrary with 1,024 tiles (places 416 tiles across rows 12..24, cols 0..31).
    {
        State state1x1;
        QVERIFY(state1x1.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
        state1x1.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        for (int t = 0; t < State::kMaxArbitraryTiles; ++t) {
            state1x1.setTileCharIndex(t, 0, 0, t & 0xFF, false);
            state1x1.setTileColorDirect(t, static_cast<uint8_t>(t & 0x0F));
        }

        const vchar64::C64ScreenBuffer screen1x1 = buildC64PreviewScreen(state1x1);
        const vchar64::C64ScreenBuffer color1x1 = buildC64PreviewColorRam(state1x1);

        // Tile 415 lands at row 24, col 31.
        QCOMPARE(screen1x1[24U * 40U + 31U], static_cast<uint8_t>(415U & 0xFFU));
        QCOMPARE(color1x1[24U * 40U + 31U], static_cast<uint8_t>(415U & 0x0FU));
        for (int r = 12; r < 25; ++r) {
            for (int c = 32; c < 40; ++c) {
                QCOMPARE(screen1x1[static_cast<size_t>(r * 40 + c)], uint8_t { 0x20U });
                QCOMPARE(color1x1[static_cast<size_t>(r * 40 + c)], uint8_t { 0x08U });
            }
        }
    }

    // 3. 8x8 Arbitrary with 1,024 tiles stops safely after row 12..19 (cols 0..31); [800..1000) untouched.
    {
        State state8x8;
        QVERIFY(state8x8.setTilePropertiesDirect(
            State::TileProperties { QSize(8, 8), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
        state8x8.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state8x8.setTileCharIndex(0, 0, 0, 0x41, false);
        state8x8.setTileCharIndex(3, 7, 7, 0x5A, false);
        state8x8.setTileCharIndex(4, 0, 0, 0x7F, false);
        state8x8.setTileColorDirect(3, 5U);
        state8x8.setTileColorDirect(4, 12U);

        const vchar64::C64ScreenBuffer screen8x8 = buildC64PreviewScreen(state8x8);
        const vchar64::C64ScreenBuffer color8x8 = buildC64PreviewColorRam(state8x8);

        QCOMPARE(screen8x8[12U * 40U + 0U], uint8_t { 0x41U });
        QCOMPARE(screen8x8[19U * 40U + 31U], uint8_t { 0x5AU });
        QCOMPARE(color8x8[19U * 40U + 31U], uint8_t { 5U });
        for (size_t idx = 800U; idx < 1000U; ++idx) {
            QCOMPARE(screen8x8[idx], uint8_t { 0x20U });
            QCOMPARE(color8x8[idx], uint8_t { 0x08U });
        }
    }

    // 4. 1-arg TileProperties overload leaves Arbitrary tile region blank rather than synthesizing.
    {
        const vchar64::C64ScreenBuffer blankArb = buildC64PreviewScreen(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
        for (size_t idx = 480U; idx < 1000U; ++idx) {
            QCOMPARE(blankArb[idx], uint8_t { 0x20U });
        }
    }
}

void TestClipboardAndNetwork::testServerPreviewArbitraryTileUpdatedAndCompositionUpdated()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    State state;
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setTileColorDirect(0, 2U);
    state.setTileColorDirect(1, 5U);
    state.setTileColorDirect(2, 7U);
    state.setTileColorDirect(3, 14U);

    // Tile 0 = { 5, 5, 5, 5 }, Tile 1 = { 5, 6, 7, 8 }.
    state.setTileCharIndex(0, 0, 0, 5, false);
    state.setTileCharIndex(0, 1, 0, 5, false);
    state.setTileCharIndex(0, 0, 1, 5, false);
    state.setTileCharIndex(0, 1, 1, 5, false);

    state.setTileCharIndex(1, 0, 0, 5, false);
    state.setTileCharIndex(1, 1, 0, 6, false);
    state.setTileCharIndex(1, 0, 1, 7, false);
    state.setTileCharIndex(1, 1, 1, 8, false);

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0xA5U });
    std::fill_n(charset.data() + 6U * 8U, 8U, uint8_t { 0xB6U });
    std::fill_n(charset.data() + 7U * 8U, 8U, uint8_t { 0xC7U });
    std::fill_n(charset.data() + 8U * 8U, 8U, uint8_t { 0xD8U });
    state.setCharsetBytes(charset.data(), charset.size());

    ServerPreview preview;
    preview.setActiveState(&state);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());

    QTRY_VERIFY(server.hasPendingConnections());
    QTcpSocket* serverSocket = server.nextPendingConnection();
    QVERIFY(serverSocket != nullptr);

    MockContikiPreviewServer contiki(serverSocket, /*autoPong=*/true);
    QTRY_VERIFY(
        preview.isConnected()
        && !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));

    // 1. tileUpdated(0) on { 5, 5, 5, 5 } must deduplicate to a single TYPE_SET_CHAR(5) packet.
    contiki.clearRecordedPackets();
    emit state.tileUpdated(0);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        int setCharCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++setCharCount;
                QCOMPARE(pkt.addrOrIdx, static_cast<uint16_t>(5U));
                QCOMPARE(std::memcmp(pkt.payload.constData(), state.getCharAtIndex(5), 8U), 0);
            }
        }
        QCOMPARE(setCharCount, 1);
    }

    // 2. tileUpdated(1) on { 5, 6, 7, 8 } emits 4 distinct TYPE_SET_CHAR packets.
    contiki.clearRecordedPackets();
    emit state.tileUpdated(1);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        std::set<uint16_t> sentSet;
        int setCharCount = 0;
        for (const ParsedWirePacket& pkt : contiki.packets()) {
            if (pkt.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++setCharCount;
                sentSet.insert(pkt.addrOrIdx);
            }
        }
        QCOMPARE(setCharCount, 4);
        QCOMPARE(sentSet, (std::set<uint16_t> { 5U, 6U, 7U, 8U }));
    }

    // 3. setTileCharIndex(1, 0, 0, 9, false) emits tileCompositionUpdated(1) -> updates 0xA5E0, 0xD800, 0xD9E0.
    contiki.clearRecordedPackets();
    state.setTileCharIndex(1, 0, 0, 9, false);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U)
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U)
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD9E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    const vchar64::C64ScreenBuffer expectedScreen = buildC64PreviewScreen(state);
    const vchar64::C64ScreenBuffer expectedColorRam = buildC64PreviewColorRam(state);
    bool sawUpdatedA5E0 = false;
    bool sawUpdatedD800 = false;
    bool sawUpdatedD9E0 = false;
    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM) && pkt.addrOrIdx == 0xA5E0U) {
            QCOMPARE(pkt.count, static_cast<uint16_t>(520U));
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(2)), uint8_t { 9U });
            QCOMPARE(std::memcmp(pkt.payload.constData(), expectedScreen.data() + 480U, 520U), 0);
            sawUpdatedA5E0 = true;
        } else if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM) && pkt.addrOrIdx == 0xD800U) {
            QCOMPARE(pkt.count, static_cast<uint16_t>(320U));
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(9)), uint8_t { 5U });
            QCOMPARE(std::memcmp(pkt.payload.constData(), expectedColorRam.data(), 320U), 0);
            sawUpdatedD800 = true;
        } else if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM) && pkt.addrOrIdx == 0xD9E0U) {
            QCOMPARE(pkt.count, static_cast<uint16_t>(520U));
            QCOMPARE(std::memcmp(pkt.payload.constData(), expectedColorRam.data() + 480U, 520U), 0);
            sawUpdatedD9E0 = true;
        }
    }
    QVERIFY(sawUpdatedA5E0);
    QVERIFY(sawUpdatedD800);
    QVERIFY(sawUpdatedD9E0);

    // 4. tileAdd() emits tileCompositionUpdated(-1) -> updates 0xA5E0 with tile 4 at cols 8..9.
    contiki.clearRecordedPackets();
    state.tileAdd();
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    const vchar64::C64ScreenBuffer expectedAddedScreen = buildC64PreviewScreen(state);
    bool sawAddedTileA5E0 = false;
    for (const ParsedWirePacket& pkt : contiki.packets()) {
        if (pkt.type == static_cast<uint8_t>(TYPE_SET_MEM) && pkt.addrOrIdx == 0xA5E0U) {
            QCOMPARE(std::memcmp(pkt.payload.constData(), expectedAddedScreen.data() + 480U, 520U), 0);
            sawAddedTileA5E0 = true;
        }
    }
    QVERIFY(sawAddedTileA5E0);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecV5BitmapCharset16BitTilesAndScreenColors()
{
    QCOMPARE(ClipboardCodec::kFormatVersion, 5U);

    // 1. v5 TILES round-trip: 1,000-char Bitmap charset (8,000 B), 16-bit LE tileTable (chars >= 256),
    //    and per-tile Screen RAM colors.
    {
        ClipboardPayload tilesPayload;
        tilesPayload.type = State::CopyRange::TILES;
        tilesPayload.offset = 0;
        tilesPayload.blockSize = 300;
        tilesPayload.skip = 0;
        tilesPayload.count = 1;
        tilesPayload.sourceRowWidth = 300;
        tilesPayload.tileProperties = State::TileProperties {
            QSize(2, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            300
        };
        tilesPayload.charset = State::makeDefaultCharsetBuffer(1000);
        tilesPayload.charset[999U * 8U + 7U] = 0xC3U;
        tilesPayload.tileColors = State::makeDefaultTileColorsBuffer(300);
        tilesPayload.tileColors[299] = 0x0EU;
        tilesPayload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(300);
        tilesPayload.tileScreenColors[299] = 0x7AU;
        tilesPayload.tileTable.resize(300U * 2U, uint16_t { 0U });
        tilesPayload.tileTable[299U * 2U + 0U] = 512U;
        tilesPayload.tileTable[299U * 2U + 1U] = 999U;

        const QByteArray encoded = ClipboardCodec::serialize(tilesPayload);
        const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(encoded);
        QVERIFY2(decoded.isOk(), decoded.isOk() ? "" : qPrintable(decoded.error().detail));
        QCOMPARE(decoded.value().charset.size(), static_cast<size_t>(1000 * 8));
        QCOMPARE(decoded.value().charset[999U * 8U + 7U], uint8_t { 0xC3U });
        QCOMPARE(decoded.value().tileColors[299], uint8_t { 0x0EU });
        QCOMPARE(decoded.value().tileScreenColors.size(), static_cast<size_t>(300));
        QCOMPARE(decoded.value().tileScreenColors[299], uint8_t { 0x7AU });
        QCOMPARE(decoded.value().tileTable[299U * 2U + 0U], uint16_t { 512U });
        QCOMPARE(decoded.value().tileTable[299U * 2U + 1U], uint16_t { 999U });

        // Truncated v5 TILES payload must fail cleanly.
        const QByteArray truncated = encoded.left(encoded.size() - 5);
        QVERIFY(!ClipboardCodec::deserialize(truncated).isOk());
    }

    // 2. v5 MAP round-trip with 16-bit tiles + $D800 mapColors + Screen RAM mapScreenColors.
    {
        ClipboardPayload mapPayload;
        mapPayload.type = State::CopyRange::MAP;
        mapPayload.offset = 0;
        mapPayload.blockSize = 3;
        mapPayload.skip = 0;
        mapPayload.count = 2;
        mapPayload.sourceRowWidth = 3;
        mapPayload.mapCells = { 10U, 500U, 1500U, 2000U, 3000U, 4095U };
        mapPayload.mapColors = { 1U, 2U, 3U, 13U, 14U, 15U };
        mapPayload.mapScreenColors = { 0x10U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU };

        const QByteArray encoded = ClipboardCodec::serialize(mapPayload);
        const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(encoded);
        QVERIFY2(decoded.isOk(), decoded.isOk() ? "" : qPrintable(decoded.error().detail));
        QCOMPARE(decoded.value().mapCells, mapPayload.mapCells);
        QCOMPARE(decoded.value().mapColors, mapPayload.mapColors);
        QCOMPARE(decoded.value().mapScreenColors, mapPayload.mapScreenColors);

        // Truncated before screen-color trailer must fail cleanly.
        const QByteArray truncated = encoded.left(encoded.size() - 3);
        QVERIFY(!ClipboardCodec::deserialize(truncated).isOk());
    }

    // 3. v5 CHARS round-trip with >2,048 B charset + tileScreenColors.
    {
        ClipboardPayload charsPayload;
        charsPayload.type = State::CopyRange::CHARS;
        charsPayload.offset = 300;
        charsPayload.blockSize = 16;
        charsPayload.skip = 0;
        charsPayload.count = 1;
        charsPayload.sourceRowWidth = 32;
        charsPayload.charset = State::makeDefaultCharsetBuffer(512);
        charsPayload.charset[315U * 8U] = 0x99U;
        charsPayload.tileColors = State::makeDefaultTileColorsBuffer(512);
        charsPayload.tileColors[315] = 0x0BU;
        charsPayload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(512);
        charsPayload.tileScreenColors[315] = 0xE2U;

        const QByteArray encoded = ClipboardCodec::serialize(charsPayload);
        const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(encoded);
        QVERIFY2(decoded.isOk(), decoded.isOk() ? "" : qPrintable(decoded.error().detail));
        QCOMPARE(decoded.value().charset.size(), static_cast<size_t>(512 * 8));
        QCOMPARE(decoded.value().charset[315U * 8U], uint8_t { 0x99U });
        QCOMPARE(decoded.value().tileScreenColors[315], uint8_t { 0xE2U });
    }
}

void TestClipboardAndNetwork::testServerPreviewBitmapModeGuardNoWirePackets()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));

    State state;
    State::CharsetBuffer bitmapCharset = State::makeDefaultCharsetBuffer(1000);
    bitmapCharset[0] = 0xAAU;
    bitmapCharset[999U * 8U] = 0x55U;
    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(1000);
    State::TileScreenColorsBuffer screenColors = State::makeDefaultTileScreenColorsBuffer(1000);
    const State::TileProperties props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 1000 };
    const State::MapBuffer map(40U * 25U, uint16_t { 0U });
    QVERIFY(state.assignImportedBuffers(
        bitmapCharset,
        tileColors,
        QSize(40, 25),
        { map },
        { },
        props,
        { },
        State::CHARACTER_MODE_BITMAP_HIRES,
        screenColors,
        { }));
    QVERIFY(state.isBitmapHiResMode());

    ServerPreview preview;
    preview.setActiveState(&state);

    QSignalSpy connectedSpy(&preview, &ServerPreview::previewConnected);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QTRY_VERIFY(connectedSpy.count() == 1 && server.hasPendingConnections());

    QTcpSocket* serverSock = server.nextPendingConnection();
    QVERIFY(serverSock != nullptr);
    MockContikiPreviewServer contiki(serverSock, true, &server);

    // 1. onConnected() in Bitmap Hi-Res must transmit zero bytes.
    QCoreApplication::processEvents();
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 2. Incremental updates and explicit sync slots in Bitmap Hi-Res must transmit zero bytes.
    state.tilePaint(0, QPoint(0, 0), State::PEN_MULTICOLOR1);
    state.setColorForPen(State::PEN_MULTICOLOR1, 7);
    preview.fileLoaded();
    preview.charsetUpdated();
    preview.bytesUpdated(0, 16);
    preview.tilePropertiesUpdated();
    preview.tileCompositionUpdated(0);
    preview.characterModeUpdated(State::CHARACTER_MODE_BITMAP_HIRES);
    QCoreApplication::processEvents();
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 3. Switching to Bitmap Multicolor and editing must also transmit zero bytes.
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    QVERIFY(state.isBitmapMulticolorMode());
    state.tilePaint(1, QPoint(2, 1), State::PEN_FOREGROUND);
    state.setColorForPen(State::PEN_FOREGROUND, 14);
    state.setColorForPen(State::PEN_BACKGROUND, 6);
    preview.fileLoaded();
    preview.charsetUpdated();
    preview.bytesUpdated(0, 32);
    QCoreApplication::processEvents();
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 4. Switching back to Text Hi-Res resumes normal wire transmission without overflow;
    //    TCP FIFO ordering guarantees full-sync begins cleanly with TYPE_SET_CHARS(0) (zero stray Bitmap packets).
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QVERIFY(!state.isBitmapMode());
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U)
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    QVERIFY(!contiki.packets().empty());
    QCOMPARE(contiki.packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(contiki.packets().front().addrOrIdx, static_cast<uint16_t>(0U));

    contiki.clearRecordedPackets();
    preview.fileLoaded();
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
        && contiki.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QVERIFY(contiki.maxObservedWindowBytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecInterleavedMax255Enforcement()
{
    ClipboardPayload validPayload;
    validPayload.type = State::CopyRange::TILES;
    validPayload.offset = 0;
    validPayload.blockSize = 1;
    validPayload.skip = 0;
    validPayload.count = 1;
    validPayload.sourceRowWidth = 1;
    validPayload.tileProperties = State::TileProperties { QSize(2, 1), 255, State::TILE_LAYOUT_FORMULA, 0 };
    validPayload.charset = State::makeDefaultCharsetBuffer(512);
    validPayload.tileColors = State::makeDefaultTileColorsBuffer(512);
    validPayload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(512);

    const QByteArray encodedValid = ClipboardCodec::serialize(validPayload);
    const vchar64::Result<ClipboardPayload> decodedValid = ClipboardCodec::deserialize(encodedValid);
    QVERIFY2(decodedValid.isOk(), decodedValid.isOk() ? "" : qPrintable(decodedValid.error().detail));
    QCOMPARE(decodedValid.value().tileProperties.interleaved, 255);

    ClipboardPayload invalidPayload = validPayload;
    invalidPayload.tileProperties.interleaved = 256;
    const QByteArray encodedInvalid = ClipboardCodec::serialize(invalidPayload);
    const vchar64::Result<ClipboardPayload> decodedInvalid = ClipboardCodec::deserialize(encodedInvalid);
    QVERIFY(!decodedInvalid.isOk());
    QCOMPARE(decodedInvalid.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestClipboardAndNetwork::testServerPreviewFlushesQueuedTextPacketsWhenEnteringBitmapMode()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));

    State state;
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

    ServerPreview preview;
    preview.setActiveState(&state);

    QSignalSpy connectedSpy(&preview, &ServerPreview::previewConnected);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QTRY_VERIFY(connectedSpy.count() == 1 && server.hasPendingConnections());

    QTcpSocket* serverSock = server.nextPendingConnection();
    QVERIFY(serverSock != nullptr);
    // Manual PONG mode holds backpressure so Text packets accumulate in _txQueue.
    MockContikiPreviewServer contiki(serverSock, /*autoPong=*/false, &server);

    QTRY_VERIFY(preview.isAwaitingPong() && !contiki.pendingPongTokens().empty());
    // Queue additional Text updates while awaiting PONG.
    preview.charsetUpdated();
    preview.tilePropertiesUpdated();
    QVERIFY(preview.queuedBytes() > 0U);

    // 1. Switching to Bitmap Hi-Res via characterModeChanged must flush _txQueue and _fullSyncPending.
    state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    QVERIFY(state.isBitmapHiResMode());
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));
    QVERIFY(!preview.isFullSyncPending());

    // Acknowledge the in-flight PING from before the mode switch; zero stale Text packets may drain.
    contiki.clearRecordedPackets();
    for (const uint8_t token : contiki.pendingPongTokens()) {
        contiki.sendPong(token);
    }
    QTRY_VERIFY(!preview.isAwaitingPong());
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 2. Return to Text Hi-Res (layout_or_buffers_changed queues charset/screen packets and triggers PING),
    //    call fileLoaded() while awaiting PONG to set _fullSyncPending = true,
    //    then transition directly to Bitmap Multicolor and invoke fileLoaded().
    const size_t priorPings = contiki.pendingPongTokens().size();
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QTRY_VERIFY(preview.isAwaitingPong() && contiki.pendingPongTokens().size() > priorPings);
    QVERIFY(!contiki.packets().empty());
    QCOMPARE(contiki.packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(contiki.packets().front().addrOrIdx, static_cast<uint16_t>(0U));
    preview.fileLoaded();
    QVERIFY(preview.isFullSyncPending());

    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    preview.fileLoaded();
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));
    QVERIFY(!preview.isFullSyncPending());

    contiki.clearRecordedPackets();
    contiki.sendPong(contiki.pendingPongTokens().back());
    QTRY_VERIFY(!preview.isAwaitingPong());
    // Graceful TCP FIN fence: peer observes disconnect only after every preceding byte is delivered.
    preview.disconnectPreview();
    QTRY_COMPARE(serverSock->state(), QAbstractSocket::UnconnectedState);
    QVERIFY2(contiki.parseError().isEmpty(), qPrintable(contiki.parseError()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
}

void TestClipboardAndNetwork::testClipboardCodec32x32ArbitraryRoundTripAndPaste()
{
    constexpr size_t kArea = 32U * 32U;

    State src;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(2048);
    // Seed distinctive bytes in the four corner glyph slots used by tiles 0 and 1.
    std::fill_n(charset.data() + 10U * 8U, 8U, uint8_t { 0x11U });
    std::fill_n(charset.data() + 500U * 8U, 8U, uint8_t { 0x22U });
    std::fill_n(charset.data() + 1000U * 8U, 8U, uint8_t { 0x33U });
    std::fill_n(charset.data() + 2047U * 8U, 8U, uint8_t { 0x44U });

    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer(4);
    tileColors = { 0x05U, 0x09U, 0x02U, 0x0CU };
    State::TileScreenColorsBuffer tileScreenColors = State::makeDefaultTileScreenColorsBuffer(4);
    tileScreenColors = { 0x12U, 0x34U, 0x56U, 0x78U };

    std::vector<uint16_t> tileTable(4U * kArea, uint16_t { 0U });
    // Tile 0 corners
    tileTable[0U] = 10U;
    tileTable[31U] = 500U;
    tileTable[31U * 32U] = 1000U;
    tileTable[31U * 32U + 31U] = 2047U;
    // Tile 1 corners
    tileTable[kArea + 0U] = 2047U;
    tileTable[kArea + 31U] = 1000U;
    tileTable[kArea + 31U * 32U] = 500U;
    tileTable[kArea + 31U * 32U + 31U] = 10U;

    QVERIFY(src.assignImportedBuffers(
        charset,
        tileColors,
        QSize(4, 1),
        { State::MapBuffer { 0U, 1U, 2U, 3U } },
        { },
        State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
        tileTable,
        State::CHARACTER_MODE_BITMAP_HIRES,
        tileScreenColors,
        { State::ScreenColorMapBuffer(4U, State::kDefaultScreenColor) }));

    State::CopyRange range { };
    range.offset = 0;
    range.blockSize = 2;
    range.skip = 0;
    range.count = 1;
    range.sourceRowWidth = 2;
    range.type = State::CopyRange::TILES;
    range.tileProperties = src.tileProperties();

    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(src, range);
    const QByteArray wire = ClipboardCodec::serialize(payload);
    const vchar64::Result<ClipboardPayload> decodedRes = ClipboardCodec::deserialize(wire);
    QVERIFY2(decodedRes.isOk(), decodedRes.isOk() ? "" : qPrintable(decodedRes.error().detail));

    const ClipboardPayload& decoded = decodedRes.value();
    QCOMPARE(decoded.tileProperties, src.tileProperties());
    QCOMPARE(decoded.tileTable, tileTable);
    QCOMPARE(decoded.charset, charset);
    QCOMPARE(decoded.tileColors.size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(decoded.tileColors[0U], uint8_t { 0x05U });
    QCOMPARE(decoded.tileColors[1U], uint8_t { 0x09U });
    QCOMPARE(decoded.tileScreenColors, tileScreenColors);

    // Paste copied tiles 0..1 into destination tiles 2..3 of a seeded 32x32 Arbitrary Bitmap State.
    State dst;
    QVERIFY(dst.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(2048),
        State::makeDefaultTileColorsBuffer(4),
        QSize(4, 1),
        { State::MapBuffer { 0U, 1U, 2U, 3U } },
        { },
        State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
        std::vector<uint16_t>(4U * kArea, uint16_t { 1U }),
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::makeDefaultTileScreenColorsBuffer(4),
        { State::ScreenColorMapBuffer(4U, State::kDefaultScreenColor) }));
    dst.clearUndoStack();

    const State::CharsetBuffer dstCharsetBefore = dst.charset();
    const std::vector<uint16_t> dstTableBefore = dst.tileTable();

    dst.paste(2, decoded);
    QCOMPARE(dst.getTileCharIndex(2, 0, 0), 10);
    QCOMPARE(dst.getTileCharIndex(2, 31, 0), 500);
    QCOMPARE(dst.getTileCharIndex(2, 0, 31), 1000);
    QCOMPARE(dst.getTileCharIndex(2, 31, 31), 2047);
    QCOMPARE(dst.getTileCharIndex(3, 0, 0), 2047);
    QCOMPARE(dst.getTileCharIndex(3, 31, 31), 10);
    QCOMPARE(dst.charset()[2047U * 8U], uint8_t { 0x44U });
    QCOMPARE(dst.tileColors()[2U], uint8_t { 0x05U });
    QCOMPARE(dst.tileColors()[3U], uint8_t { 0x09U });
    QCOMPARE(dst.getScreenColorForTile(2), uint8_t { 0x12U });
    QCOMPARE(dst.getScreenColorForTile(3), uint8_t { 0x34U });

    dst.undo();
    QCOMPARE(dst.charset(), dstCharsetBefore);
    QCOMPARE(dst.tileTable(), dstTableBefore);

    dst.redo();
    QCOMPARE(dst.getTileCharIndex(2, 31, 31), 2047);
    QCOMPARE(dst.charset()[2047U * 8U], uint8_t { 0x44U });

    // Invalid (33, 1) and (1, 33) envelopes must be rejected with ErrorCode::InvalidDimensions.
    for (const QSize badSize : { QSize(State::MAX_TILE_WIDTH + 1, 1), QSize(1, State::MAX_TILE_HEIGHT + 1) }) {
        ClipboardPayload invalidPayload = payload;
        invalidPayload.tileProperties.size = badSize;
        const QByteArray invalidWire = ClipboardCodec::serialize(invalidPayload);
        const vchar64::Result<ClipboardPayload> invalidRes = ClipboardCodec::deserialize(invalidWire);
        QVERIFY(!invalidRes.isOk());
        QCOMPARE(invalidRes.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
}

void TestClipboardAndNetwork::testC64PreviewBuilders32x13And32x32BoundsSafety()
{
    // (1) 32x13 Arbitrary Text State (exact fit in C64 preview rows 12..24, cols 0..31):
    //     tile 0 fills rows 12..24 cols 0..31, cols 32..39 remain 0x20, tile 1 is not placed.
    {
        constexpr int kTw = 32;
        constexpr int kTh = 13;
        constexpr size_t kArea = static_cast<size_t>(kTw * kTh);

        State state;
        std::vector<uint16_t> tileTable(2U * kArea, uint16_t { 0x41U });
        for (size_t i = 0U; i < kArea; ++i) {
            tileTable[i] = static_cast<uint16_t>((i + 1U) & 0xFFU);
            tileTable[kArea + i] = uint16_t { 0xEEU };
        }
        tileTable[0U] = 0x11U; // (0, 0)
        tileTable[31U] = 0x22U; // (31, 0)
        tileTable[12U * 32U] = 0x33U; // (0, 12)
        tileTable[12U * 32U + 31U] = 0x44U; // (31, 12)

        State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
        colors[0U] = 5U;
        colors[1U] = 7U;
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            colors,
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(kTw, kTh), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tileTable,
            State::CHARACTER_MODE_HIRES));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(state);
        for (int r = 0; r < kTh; ++r) {
            for (int c = 0; c < kTw; ++c) {
                const size_t screenOff = static_cast<size_t>((vchar64::kC64TileStartRow + r) * vchar64::kC64ScreenCols + c);
                const uint8_t expectedChar = static_cast<uint8_t>(tileTable[static_cast<size_t>(r * kTw + c)] & 0xFFU);
                QCOMPARE(screen[screenOff], expectedChar);
            }
            for (int c = kTw; c < vchar64::kC64ScreenCols; ++c) {
                const size_t screenOff = static_cast<size_t>((vchar64::kC64TileStartRow + r) * vchar64::kC64ScreenCols + c);
                QCOMPARE(screen[screenOff], uint8_t { 0x20U });
            }
        }

        const vchar64::C64ScreenBuffer colorRam = vchar64::buildC64PreviewColorRam(state);
        for (int r = 0; r < kTh; ++r) {
            for (int c = 0; c < kTw; ++c) {
                const size_t off = static_cast<size_t>((vchar64::kC64TileStartRow + r) * vchar64::kC64ScreenCols + c);
                QCOMPARE(colorRam[off], uint8_t { 0x05U });
            }
            for (int c = kTw; c < vchar64::kC64ScreenCols; ++c) {
                const size_t off = static_cast<size_t>((vchar64::kC64TileStartRow + r) * vchar64::kC64ScreenCols + c);
                QCOMPARE(colorRam[off], uint8_t { 0x08U });
            }
        }
    }

    // (2) Oversized-for-preview Arbitrary Text States (32x14, 16x25, 32x32):
    //     charset rows 0..7 intact, tile preview rows 12..24 untouched (0x20 screen / 0x08 color RAM).
    for (const QSize size : { QSize(32, 14), QSize(16, 25), QSize(32, 32) }) {
        State state;
        const size_t area = static_cast<size_t>(size.width() * size.height());
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(1, 1),
            { State::MapBuffer { 0U } },
            { },
            State::TileProperties { size, 1, State::TILE_LAYOUT_ARBITRARY, 1 },
            std::vector<uint16_t>(area, uint16_t { 0x41U }),
            State::CHARACTER_MODE_HIRES));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(state);
        for (int r = 0; r < vchar64::kC64CharsetRows; ++r) {
            for (int c = 0; c < vchar64::kC64CharsetCols; ++c) {
                const size_t off = static_cast<size_t>(r * vchar64::kC64ScreenCols + c);
                QCOMPARE(screen[off], static_cast<uint8_t>(r * vchar64::kC64CharsetCols + c));
            }
        }
        for (size_t off = vchar64::kC64TileRegionOffset; off < vchar64::kC64ScreenBytes; ++off) {
            QCOMPARE(screen[off], uint8_t { 0x20U });
        }

        const vchar64::C64ScreenBuffer colorRam = vchar64::buildC64PreviewColorRam(state);
        for (size_t off = vchar64::kC64TileRegionOffset; off < vchar64::kC64ScreenBytes; ++off) {
            QCOMPARE(colorRam[off], uint8_t { 0x08U });
        }
    }

    // (3) 32x32 Formulaic TileProperties (1,024 > 256 -> max_tiles = 0, zero div-by-zero)
    //     and (4) invalid 33x1 / 1x33 TileProperties -> rows 12..24 remain clean 0x20.
    for (const QSize size : {
             QSize(32, 32),
             QSize(State::MAX_TILE_WIDTH + 1, 1),
             QSize(1, State::MAX_TILE_HEIGHT + 1),
         }) {
        const State::TileProperties props { size, 1, State::TILE_LAYOUT_FORMULA, 0 };
        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(props);
        for (size_t off = vchar64::kC64TileRegionOffset; off < vchar64::kC64ScreenBytes; ++off) {
            QCOMPARE(screen[off], uint8_t { 0x20U });
        }
    }
}

void TestClipboardAndNetwork::testLivePreviewPerCharDefColorRamAndServerPackets()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QVERIFY(state.setTilePropertiesDirect(
        State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1 }));
    state.setTileCharIndex(0, 0, 0, 1);
    state.setTileCharIndex(0, 1, 0, 2);
    state.setCharColorDirect(1, 0x03U);
    state.setCharColorDirect(2, 0x0AU);

    // Verify pure buildC64PreviewColorRam() writes per-char colors in both charset (rows 0..7)
    // and multi-char tile preview (rows 12..24).
    const vchar64::C64ScreenBuffer colorRam = vchar64::buildC64PreviewColorRam(state);
    QCOMPARE(colorRam[1U], uint8_t { 0x03U });
    QCOMPARE(colorRam[2U], uint8_t { 0x0AU });
    const size_t tile0_col0 = static_cast<size_t>(vchar64::kC64TileStartRow * vchar64::kC64ScreenCols + 0);
    const size_t tile0_col1 = static_cast<size_t>(vchar64::kC64TileStartRow * vchar64::kC64ScreenCols + 1);
    QCOMPARE(colorRam[tile0_col0], uint8_t { 0x03U });
    QCOMPARE(colorRam[tile0_col1], uint8_t { 0x0AU });

    // Verify ServerPreview emits TYPE_SET_MEM to $D800 on charColorUpdated in PER_CHAR_DEF.
    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& mockServer = *harness.contiki;
    mockServer.clearRecordedPackets();

    // Update char 2's color via undoable API -> emits charColorUpdated(2) -> sends exactly 2 $D800 TYPE_SET_MEM packets.
    state.setColorForPenForChar(State::PEN_FOREGROUND, 0x0EU, 2);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && mockServer.hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));

    int charsetColorMemCount = 0;
    int tileColorMemCount = 0;
    for (const ParsedWirePacket& pkt : mockServer.packets()) {
        if (pkt.type == TYPE_SET_MEM && pkt.addrOrIdx == 0xD800U) {
            ++charsetColorMemCount;
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(2)), uint8_t { 0x0EU });
        }
        if (pkt.type == TYPE_SET_MEM
            && pkt.addrOrIdx == static_cast<uint16_t>(0xD800U + vchar64::kC64TileRegionOffset)) {
            ++tileColorMemCount;
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(0)), uint8_t { 0x03U });
            QCOMPARE(static_cast<uint8_t>(pkt.payload.at(1)), uint8_t { 0x0EU });
        }
    }
    QCOMPARE(charsetColorMemCount, 1);
    QCOMPARE(tileColorMemCount, 1);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecCharsMetadataPreservationAndBackCompat()
{
    // (1) CHARS round-trip with _charColors, _charScreenColors, and _charMaterials in v5 flags.
    State src;
    src.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    src.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    src.setCharColorDirect(4, 0x0CU);
    src.setCharScreenColorDirect(4, 0x72U);
    src.setCharMaterialDirect(4, 0x0BU);
    State::CharsetBuffer srcCharset = src.charset();
    std::fill_n(srcCharset.data() + 4U * 8U, 8U, uint8_t { 0xA5U });
    src.setCharsetBytes(srcCharset.data(), srcCharset.size());

    State::CopyRange range { };
    range.type = State::CopyRange::CHARS;
    range.offset = 4;
    range.blockSize = 1;
    range.skip = 0;
    range.count = 1;

    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(src, range);
    QVERIFY(!payload.charColors.empty());
    QVERIFY(!payload.charScreenColors.empty());
    QVERIFY(!payload.charMaterials.empty());
    QCOMPARE(payload.charColors[4], uint8_t { 0x0CU });
    QCOMPARE(payload.charScreenColors[4], uint8_t { 0x72U });
    QCOMPARE(payload.charMaterials[4], uint8_t { 0x0BU });

    const QByteArray wire = ClipboardCodec::serialize(payload);
    const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(wire);
    QVERIFY(decoded.isOk());
    QCOMPARE(decoded.value().charColors[4], uint8_t { 0x0CU });
    QCOMPARE(decoded.value().charScreenColors[4], uint8_t { 0x72U });
    QCOMPARE(decoded.value().charMaterials[4], uint8_t { 0x0BU });

    // Paste into destination State at char 10 + Undo/Redo!
    State dst;
    dst.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    dst.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    dst.clearUndoStack();
    dst.paste(10, decoded.value());
    QCOMPARE(dst.charset()[10U * 8U], uint8_t { 0xA5U });
    QCOMPARE(dst.charColors()[10], uint8_t { 0x0CU });
    QCOMPARE(dst.getScreenColorForChar(10), uint8_t { 0x72U });
    QCOMPARE(dst.getCharMaterial(10), uint8_t { 0x0BU });
    dst.undo();
    QCOMPARE(dst.charColors()[10], State::TILE_COLORS_DEFAULT);
    QCOMPARE(dst.getCharMaterial(10), uint8_t { 0U });

    // (2) Backwards compatibility: v5 payload with flags == 0 (no char metadata) still deserializes cleanly.
    ClipboardPayload legacyV5;
    legacyV5.type = State::CopyRange::CHARS;
    legacyV5.offset = 0;
    legacyV5.blockSize = 1;
    legacyV5.count = 1;
    const QByteArray legacyWire = ClipboardCodec::serialize(legacyV5);
    const vchar64::Result<ClipboardPayload> legacyDecoded = ClipboardCodec::deserialize(legacyWire);
    QVERIFY(legacyDecoded.isOk());
    QVERIFY(legacyDecoded.value().charColors.empty());
    QVERIFY(legacyDecoded.value().charScreenColors.empty());
    QVERIFY(legacyDecoded.value().charMaterials.empty());
}

void TestClipboardAndNetwork::testClipboardCodecTightMapOffsetAndSkipRejection()
{
    // A tight MAP payload (cellCount == blockSize * count) must have offset == 0 and skip == 0;
    // otherwise PasteCommand's strided read would overrun or misindex payload.mapCells.
    ClipboardPayload tight_bad_offset;
    tight_bad_offset.type = State::CopyRange::MAP;
    tight_bad_offset.offset = 3; // invalid for tight payload
    tight_bad_offset.blockSize = 2;
    tight_bad_offset.skip = 0;
    tight_bad_offset.count = 2;
    tight_bad_offset.sourceRowWidth = 2;
    tight_bad_offset.mapCells = { 1U, 2U, 3U, 4U };
    const QByteArray wire_bad_offset = ClipboardCodec::serialize(tight_bad_offset);
    const auto res_bad_offset = ClipboardCodec::deserialize(wire_bad_offset);
    QVERIFY(!res_bad_offset.isOk());
    QCOMPARE(res_bad_offset.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

    ClipboardPayload tight_bad_skip = tight_bad_offset;
    tight_bad_skip.offset = 0;
    tight_bad_skip.skip = 1; // invalid for tight payload
    const QByteArray wire_bad_skip = ClipboardCodec::serialize(tight_bad_skip);
    const auto res_bad_skip = ClipboardCodec::deserialize(wire_bad_skip);
    QVERIFY(!res_bad_skip.isOk());
    QCOMPARE(res_bad_skip.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

    // Valid tight payload (offset == 0, skip == 0) still deserializes cleanly.
    ClipboardPayload tight_valid = tight_bad_offset;
    tight_valid.offset = 0;
    tight_valid.skip = 0;
    const QByteArray wire_valid = ClipboardCodec::serialize(tight_valid);
    const auto res_valid = ClipboardCodec::deserialize(wire_valid);
    QVERIFY(res_valid.isOk());
    QCOMPARE(res_valid.value().mapCells, tight_valid.mapCells);
}

void TestClipboardAndNetwork::testServerPreviewErrorsTimeoutsFragmentationAndResync()
{
    // 1. Empty/whitespace host and port 0 fail fast with previewError.
    {
        ServerPreview preview;
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        preview.connectPreview(QString(), 6464);
        QCOMPARE(error_spy.count(), 1);
        QVERIFY(!preview.isConnecting());

        preview.connectPreview(QStringLiteral("   "), 6464);
        QCOMPARE(error_spy.count(), 2);

        preview.connectPreview(QStringLiteral("127.0.0.1"), 0);
        QCOMPARE(error_spy.count(), 3);
        QVERIFY(!preview.isConnected());
    }

    // 2. Connection refused emits previewError cleanly.
    {
        QTcpServer temp_server;
        QVERIFY(temp_server.listen(QHostAddress::LocalHost, 0));
        const quint16 unused_port = temp_server.serverPort();
        temp_server.close();

        ServerPreview preview;
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        preview.connectPreview(QStringLiteral("127.0.0.1"), unused_port);
        QTRY_VERIFY(error_spy.count() >= 1);
        QVERIFY(!preview.isConnected());
        QVERIFY(!preview.isConnecting());
    }

    // 3. Reconnect while already connected cleanly tears down old link and syncs on the new server.
    {
        State state;
        LoopbackPreviewHarness harness1;
        QVERIFY(harness1.connectWithState(&state));

        QTcpServer server2;
        QVERIFY(server2.listen(QHostAddress::LocalHost, 0));

        QSignalSpy disconnected_spy(&harness1.preview, &ServerPreview::previewDisconnected);
        QSignalSpy connected_spy(&harness1.preview, &ServerPreview::previewConnected);
        harness1.preview.connectPreview(QStringLiteral("127.0.0.1"), server2.serverPort());

        QTRY_VERIFY(server2.hasPendingConnections() && connected_spy.count() == 1);
        QCOMPARE(disconnected_spy.count(), 1);
        QTcpSocket* const sock2 = server2.nextPendingConnection();
        QVERIFY(sock2 != nullptr);
        MockContikiPreviewServer contiki2(sock2, /*autoPong=*/true, &server2);
        QTRY_VERIFY(contiki2.hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        harness1.preview.disconnectPreview();
    }

    // 4. Connect timeout slot aborts an in-flight connection immediately and emits previewError + previewDisconnected.
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        ServerPreview preview;
        preview.setConnectTimeoutMs(50);
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);
        preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
        QVERIFY(preview.isConnecting());

        QVERIFY(QMetaObject::invokeMethod(&preview, "onConnectTimeout", Qt::DirectConnection));
        QCOMPARE(error_spy.count(), 1);
        QVERIFY(error_spy.first().first().toString().contains(QStringLiteral("timed out"), Qt::CaseInsensitive));
        QCOMPARE(disconnected_spy.count(), 0); // Never reached ConnectedState
        QVERIFY(!preview.isConnected());
        QVERIFY(!preview.isConnecting());
    }

    // 5. PONG watchdog timeout (50 ms) aborts stalled peer and emits previewError + previewDisconnected.
    {
        State state;
        LoopbackPreviewHarness harness;
        harness.preview.setPongTimeoutMs(50);
        QVERIFY(harness.connectWithState(&state, /*auto_pong=*/false, /*wait_initial_sync=*/false));
        QTRY_VERIFY(harness.preview.isAwaitingPong());

        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }

    // 6. Fragmented 1-byte TYPE_PONG and stale/mismatched token handling.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(&state, /*auto_pong=*/false, /*wait_initial_sync=*/false));
        QTRY_VERIFY(harness.preview.isAwaitingPong() && !harness.contiki->pendingPongTokens().empty());

        const uint8_t expected_token = harness.contiki->pendingPongTokens().front();
        // Send a stale/wrong token first -> must be ignored (still awaiting PONG).
        harness.contiki->sendPong(static_cast<uint8_t>(expected_token ^ 0xFFU));
        if (harness.serverSocket->bytesToWrite() > 0) {
            QVERIFY(harness.serverSocket->waitForBytesWritten(1000));
        }
        QCoreApplication::processEvents();
        QVERIFY(harness.preview.isAwaitingPong());
        QCOMPARE(harness.contiki->pendingPongTokens().size(), static_cast<size_t>(1U));

        // Send the real TYPE_PONG split across two 1-byte TCP writes.
        const char type_byte = static_cast<char>(TYPE_PONG);
        const char token_byte = static_cast<char>(expected_token);
        harness.serverSocket->write(&type_byte, 1);
        harness.serverSocket->flush();
        if (harness.serverSocket->bytesToWrite() > 0) {
            QVERIFY(harness.serverSocket->waitForBytesWritten(1000));
        }
        QCoreApplication::processEvents();
        QVERIFY(harness.preview.isAwaitingPong());
        QCOMPARE(harness.contiki->pendingPongTokens().size(), static_cast<size_t>(1U));

        harness.serverSocket->write(&token_byte, 1);
        harness.serverSocket->flush();
        QTRY_VERIFY(harness.contiki->pendingPongTokens().size() >= 2U);

        harness.contiki->setAutoPong(true);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        harness.preview.disconnectPreview();
    }

    // 7. Invalid peer wire byte and inbound >64-byte flood both abort immediately with previewError.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(&state));

        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        const char invalid_byte = static_cast<char>(0xFFU);
        harness.serverSocket->write(&invalid_byte, 1);
        harness.serverSocket->flush();

        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(&state));

        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QByteArray flood;
        flood.reserve(80);
        for (int i = 0; i < 40; ++i) {
            flood.append(static_cast<char>(TYPE_PONG));
            flood.append(static_cast<char>(i & 0xFF));
        }
        harness.serverSocket->write(flood);
        harness.serverSocket->flush();

        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }

    // 8. Destroying the bound State mid-session cleanly detaches ServerPreview without dangling pointer UB.
    {
        auto owned_state = std::make_unique<State>();
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(owned_state.get()));
        harness.contiki->clearRecordedPackets();

        owned_state.reset();
        QCOMPARE(harness.preview.activeState(), nullptr);
        harness.preview.fileLoaded();
        harness.preview.charsetUpdated();
        // Graceful TCP FIN fence guarantees zero bytes arrived prior to disconnect.
        harness.preview.disconnectPreview();
        QTRY_COMPARE(harness.serverSocket->state(), QAbstractSocket::UnconnectedState);
        QVERIFY(harness.contiki->packets().empty());
    }

    // 9. Leaving ECM -> Hi-Res AND leaving Bitmap -> Hi-Res both trigger a full resync (sending chars 128..255).
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(&state));
        QVERIFY(!harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U));

        harness.contiki->clearRecordedPackets();
        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U)
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        harness.preview.disconnectPreview();
    }
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
        LoopbackPreviewHarness harness;
        QVERIFY(harness.connectWithState(&state, /*auto_pong=*/true, /*wait_initial_sync=*/false));
        QCoreApplication::processEvents();
        QVERIFY(harness.contiki->packets().empty());

        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U)
            && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        QVERIFY(!harness.contiki->packets().empty());
        QCOMPARE(harness.contiki->packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
        QCOMPARE(harness.contiki->packets().front().addrOrIdx, static_cast<uint16_t>(0U));
        harness.preview.disconnectPreview();
    }
}

void TestClipboardAndNetwork::testServerPreviewSkipsIdenticalColorRamOnTileSelection()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setTileColorDirect(0, 1U);
    state.setTileColorDirect(1, 2U);
    state.setTileColorDirect(2, 5U);

    LoopbackPreviewHarness harness;
    QVERIFY(harness.connectWithState(&state));
    harness.contiki->clearRecordedPackets();

    // Selecting different tiles in PER_TILE mode emits colorPropertiesUpdated(PEN_FOREGROUND)
    // for UI swatches, but Color RAM has not changed -> zero TYPE_SET_MEM packets transmitted.
    state.setTileIndex(1);
    state.setTileIndex(2);
    harness.preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !harness.preview.isAwaitingPong()
        && harness.preview.queuedBytes() == 0U
        && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    QVERIFY(!harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    QVERIFY(!harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD9E0U));

    // Mutating tile 2's actual color changes Color RAM -> TYPE_SET_MEM IS transmitted.
    state.setColorForPen(State::PEN_FOREGROUND, 7);
    QTRY_VERIFY(
        !harness.preview.isAwaitingPong()
        && harness.preview.queuedBytes() == 0U
        && harness.contiki->hasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    harness.preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecV5AdversarialRejection()
{
    // Wire header layout for v5:
    //   [0..7]   magic (8 B)
    //   [8..11]  version = 5 (quint32 LE)
    //   [12..47] type, offset, blockSize, skip, count, sourceRowWidth, tw, th, interleaved (9 x qint32 LE)
    //   [48]     layout_mode (quint8)
    //   [49]     flags (quint8)
    //   [50..51] reserved1, reserved2
    //   [52..55] wire_tile_count (quint32 LE)
    //   [56..59] wire_charset_bytes (quint32 LE)
    //   [60..63] byte_count (quint32 LE)
    constexpr qsizetype kFlagsOffset = 49;
    constexpr qsizetype kCharsetBytesOffset = 56;

    // Build baseline valid v5 CHARS, Arbitrary TILES, and MAP payloads.
    ClipboardPayload chars_payload;
    chars_payload.type = State::CopyRange::CHARS;
    chars_payload.offset = 0;
    chars_payload.blockSize = 2;
    chars_payload.skip = 0;
    chars_payload.count = 1;
    chars_payload.sourceRowWidth = 16;
    chars_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
    chars_payload.charset = State::makeDefaultCharsetBuffer(256);
    chars_payload.tileColors = State::makeDefaultTileColorsBuffer(256);
    const QByteArray valid_chars = ClipboardCodec::serialize(chars_payload);
    QVERIFY(ClipboardCodec::deserialize(valid_chars).isOk());

    ClipboardPayload tiles_payload;
    tiles_payload.type = State::CopyRange::TILES;
    tiles_payload.offset = 0;
    tiles_payload.blockSize = 1;
    tiles_payload.skip = 0;
    tiles_payload.count = 1;
    tiles_payload.sourceRowWidth = 1;
    tiles_payload.tileProperties = State::TileProperties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 };
    tiles_payload.charset = State::makeDefaultCharsetBuffer(256);
    tiles_payload.tileColors = State::makeDefaultTileColorsBuffer(2);
    tiles_payload.tileTable = { 0U, 1U, 2U, 3U };
    const QByteArray valid_tiles = ClipboardCodec::serialize(tiles_payload);
    QVERIFY(ClipboardCodec::deserialize(valid_tiles).isOk());

    ClipboardPayload map_payload;
    map_payload.type = State::CopyRange::MAP;
    map_payload.offset = 0;
    map_payload.blockSize = 2;
    map_payload.skip = 0;
    map_payload.count = 2;
    map_payload.sourceRowWidth = 2;
    map_payload.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
    map_payload.mapCells = { 1U, 2U, 3U, 4U };
    map_payload.mapColors = { 1U, 2U, 3U, 4U };
    map_payload.mapScreenColors = { 0x12U, 0x34U, 0x56U, 0x78U };
    const QByteArray valid_map = ClipboardCodec::serialize(map_payload);
    QVERIFY(ClipboardCodec::deserialize(valid_map).isOk());

    // 1. Unknown/unsupported flags bits rejected across CHARS, TILES, and MAP.
    {
        QByteArray bad = valid_chars;
        bad[kFlagsOffset] = static_cast<char>(0x80U);
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    {
        QByteArray bad = valid_tiles;
        bad[kFlagsOffset] = static_cast<char>(0x02U); // CHAR_COLORS bit illegal on TILES
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    {
        QByteArray bad = valid_map;
        bad[kFlagsOffset] = static_cast<char>(0x01U); // SCREEN_COLORS flag illegal on MAP
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2. Invalid wire_charset_bytes: != 0 on MAP; 0, non-multiple of 8, or > 32768 on CHARS/TILES.
    {
        QByteArray bad = valid_map;
        qToLittleEndian<quint32>(8U, reinterpret_cast<uchar*>(bad.data() + kCharsetBytesOffset));
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    for (const quint32 bad_charset_bytes : { 0U, 13U, static_cast<quint32>(State::kMaxBitmapChars * 8 + 8) }) {
        QByteArray bad = valid_chars;
        qToLittleEndian<quint32>(bad_charset_bytes, reinterpret_cast<uchar*>(bad.data() + kCharsetBytesOffset));
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 3. Out-of-bounds 16-bit tileTable char index (>= char_count = 256) rejected.
    {
        QByteArray bad = valid_tiles;
        // Last 2 bytes of valid_tiles hold tileTable[3] (16-bit LE).
        qToLittleEndian<quint16>(256U, reinterpret_cast<uchar*>(bad.data() + bad.size() - 2));
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 4. Mismatched MAP screen_color_bytes (!= 0 && != expected_cell_count = 4) rejected.
    {
        QByteArray bad = valid_map;
        // Trailer layout at end of valid_map: [screen_color_bytes:4B][screen_colors:4B]
        const qsizetype screen_count_offset = bad.size() - 8;
        qToLittleEndian<quint32>(3U, reinterpret_cast<uchar*>(bad.data() + screen_count_offset));
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 5. Trailing garbage byte appended to CHARS and MAP payloads rejected.
    {
        QByteArray bad = valid_chars;
        bad.append('\xEE');
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
    }
    {
        QByteArray bad = valid_map;
        bad.append('\xEE');
        const auto res = ClipboardCodec::deserialize(bad);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileTooSmall);
    }
}

QTEST_GUILESS_MAIN(TestClipboardAndNetwork)
#include "tst_clipboard_and_network.moc"
