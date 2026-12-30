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

// Headless QTest suite verifying ClipboardCodec, ServerPreview TCP wire
// framing, and AutoUpdater.
//
// Exercises VC64CLIP v1..v5 clipboard fuzzing and bounds rejection, loopback
// TCP vchar64d Contiki wire framing (TYPE_HELLO, TYPE_SET_CHARS chunking,
// TYPE_SET_MEM chunking, TYPE_PING ACK gating and back-pressure flushing,
// active-document isolation, and socket teardown cleanup), and AutoUpdater
// HTTPS enforcement plus semantic version ordering.

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include <QAbstractSocket>
#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHostAddress>
#include <QIODevice>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPoint>
#include <QSettings>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtEndian>
#include <QtGlobal>
#include <QtTest>

#include "autoupdater.h"
#include "core/clipboardcodec.h"
#include "core/result.h"
#include "preview/c64previewlayout.h"
#include "serverpreview.h"
#include "serverprotocol.h"
#include "state.h"

namespace {

constexpr char kClipMagic[8] = { 'V', 'C', '6', '4', 'C', 'L', 'I', 'P' };

// Decoded Contiki vchar64d wire frame captured by MockContikiPreviewServer.
struct ParsedWirePacket {
    uint8_t type = 0;
    uint16_t address_or_index = 0;
    uint16_t count = 0;
    uint8_t value_or_token = 0;
    QByteArray payload;
    QByteArray raw_frame;
    int wire_byte_size = 0;
};

// Reads a little-endian 16-bit unsigned integer from `buffer` at `offset`.
[[nodiscard]] uint16_t ReadUint16LE(const QByteArray& buffer, qsizetype offset) noexcept
{
    uint16_t raw = 0;
    std::memcpy(&raw, buffer.constData() + offset, sizeof(raw));
    return qFromLittleEndian(raw);
}

// Incrementally parses complete Contiki `vchar64d` frames from `rx_stream` and
// appends them to `out_packets`. Leaves any trailing partial frame in
// `rx_stream` so TCP stream fragmentation across `readyRead` chunks is handled
// deterministically. Returns false and populates `out_error` on an unknown
// packet opcode.
[[nodiscard]] bool ConsumeWirePackets(
    QByteArray& rx_stream,
    std::vector<ParsedWirePacket>& out_packets,
    QString& out_error)
{
    while (!rx_stream.isEmpty()) {
        const uint8_t type = static_cast<uint8_t>(rx_stream.at(0));
        ParsedWirePacket packet;
        packet.type = type;

        switch (type) {
        case TYPE_HELLO: {
            if (rx_stream.size() < 2) {
                return true;
            }
            packet.value_or_token = static_cast<uint8_t>(rx_stream.at(1));
            packet.wire_byte_size = 2;
            break;
        }
        case TYPE_SET_BYTE_FOR_CHAR: {
            if (rx_stream.size() < 4) {
                return true;
            }
            packet.address_or_index = ReadUint16LE(rx_stream, 1);
            packet.value_or_token = static_cast<uint8_t>(rx_stream.at(3));
            packet.wire_byte_size = 4;
            break;
        }
        case TYPE_SET_CHAR: {
            if (rx_stream.size() < 10) {
                return true;
            }
            packet.address_or_index = static_cast<uint8_t>(rx_stream.at(1));
            packet.count = 1;
            packet.payload = rx_stream.mid(2, 8);
            packet.wire_byte_size = 10;
            break;
        }
        case TYPE_SET_CHARS: {
            if (rx_stream.size() < 3) {
                return true;
            }
            const uint8_t char_index = static_cast<uint8_t>(rx_stream.at(1));
            const uint8_t char_count = static_cast<uint8_t>(rx_stream.at(2));
            const qsizetype payload_bytes = static_cast<qsizetype>(char_count) * 8;
            if (rx_stream.size() < 3 + payload_bytes) {
                return true;
            }
            packet.address_or_index = char_index;
            packet.count = char_count;
            packet.payload = rx_stream.mid(3, payload_bytes);
            packet.wire_byte_size = static_cast<int>(3 + payload_bytes);
            break;
        }
        case TYPE_SET_MEM: {
            if (rx_stream.size() < 5) {
                return true;
            }
            const uint16_t address = ReadUint16LE(rx_stream, 1);
            const uint16_t count = ReadUint16LE(rx_stream, 3);
            if (rx_stream.size() < 5 + static_cast<qsizetype>(count)) {
                return true;
            }
            packet.address_or_index = address;
            packet.count = count;
            packet.payload = rx_stream.mid(5, static_cast<qsizetype>(count));
            packet.wire_byte_size = 5 + static_cast<int>(count);
            break;
        }
        case TYPE_POKE: {
            if (rx_stream.size() < 4) {
                return true;
            }
            packet.address_or_index = ReadUint16LE(rx_stream, 1);
            packet.value_or_token = static_cast<uint8_t>(rx_stream.at(3));
            packet.wire_byte_size = 4;
            break;
        }
        case TYPE_FILL: {
            if (rx_stream.size() < 6) {
                return true;
            }
            packet.address_or_index = ReadUint16LE(rx_stream, 1);
            packet.value_or_token = static_cast<uint8_t>(rx_stream.at(3));
            packet.count = ReadUint16LE(rx_stream, 4);
            packet.wire_byte_size = 6;
            break;
        }
        case TYPE_PING:
        case TYPE_PONG: {
            if (rx_stream.size() < 2) {
                return true;
            }
            packet.value_or_token = static_cast<uint8_t>(rx_stream.at(1));
            packet.wire_byte_size = 2;
            break;
        }
        case TYPE_BYEBYE: {
            packet.wire_byte_size = 1;
            break;
        }
        default: {
            out_error = QStringLiteral("Unknown wire packet type: %1").arg(static_cast<int>(type));
            return false;
        }
        }

        packet.raw_frame = rx_stream.left(packet.wire_byte_size);
        rx_stream.remove(0, packet.wire_byte_size);
        out_packets.push_back(std::move(packet));
    }

    return true;
}

// Loopback mock of Contiki `server/vchar64d.c` tracking 1,400-byte uIP windows.
class MockContikiPreviewServer final : public QObject {
    Q_OBJECT

public:
    explicit MockContikiPreviewServer(QTcpSocket* socket, bool auto_pong = true, QObject* parent = nullptr)
        : QObject(parent)
        , socket_(socket)
        , auto_pong_(auto_pong)
    {
        QObject::connect(socket_, &QIODevice::readyRead, this, &MockContikiPreviewServer::OnReadyRead);
        if (socket_->bytesAvailable() > 0) {
            OnReadyRead();
        }
    }

    void SetAutoPong(bool enabled)
    {
        auto_pong_ = enabled;
        if (auto_pong_) {
            FlushPendingPongs();
        }
    }

    void FlushPendingPongs()
    {
        while (!pending_pong_tokens_.empty()) {
            const uint8_t token = pending_pong_tokens_.front();
            pending_pong_tokens_.erase(pending_pong_tokens_.begin());
            SendPong(token);
        }
    }

    void SendPong(uint8_t token)
    {
        QByteArray pong(2, '\0');
        pong[0] = static_cast<char>(static_cast<uint8_t>(TYPE_PONG));
        pong[1] = static_cast<char>(token);
        current_window_bytes_ = 0;
        socket_->write(pong);
        socket_->flush();
    }

    void ClearRecordedPackets()
    {
        packets_.clear();
    }

    [[nodiscard]] bool HasPacket(uint8_t type, uint16_t address_or_index) const noexcept
    {
        return std::any_of(packets_.begin(), packets_.end(), [type, address_or_index](const ParsedWirePacket& packet) {
            return packet.type == type && packet.address_or_index == address_or_index;
        });
    }

    [[nodiscard]] const std::vector<ParsedWirePacket>& packets() const noexcept { return packets_; }
    [[nodiscard]] int max_observed_window_bytes() const noexcept { return max_observed_window_bytes_; }
    [[nodiscard]] const QString& parse_error() const noexcept { return parse_error_; }
    [[nodiscard]] const std::vector<uint8_t>& pending_pong_tokens() const noexcept { return pending_pong_tokens_; }

private slots:
    void OnReadyRead()
    {
        rx_stream_.append(socket_->readAll());
        std::vector<ParsedWirePacket> newly_parsed;
        if (!ConsumeWirePackets(rx_stream_, newly_parsed, parse_error_)) {
            return;
        }

        for (ParsedWirePacket& packet : newly_parsed) {
            current_window_bytes_ += packet.wire_byte_size;
            max_observed_window_bytes_ = std::max(max_observed_window_bytes_, current_window_bytes_);

            if (packet.type == static_cast<uint8_t>(TYPE_PING)) {
                if (auto_pong_) {
                    SendPong(packet.value_or_token);
                } else {
                    pending_pong_tokens_.push_back(packet.value_or_token);
                }
            }
            packets_.push_back(std::move(packet));
        }
    }

private:
    QTcpSocket* socket_ = nullptr;
    bool auto_pong_ = true;
    QByteArray rx_stream_;
    std::vector<ParsedWirePacket> packets_;
    std::vector<uint8_t> pending_pong_tokens_;
    int current_window_bytes_ = 0;
    int max_observed_window_bytes_ = 0;
    QString parse_error_;
};

// Reusable loopback TCP harness connecting a local ServerPreview to a
// MockContikiPreviewServer.
struct LoopbackPreviewHarness {
    QTcpServer server;
    ServerPreview preview;
    QTcpSocket* server_socket = nullptr;
    std::unique_ptr<MockContikiPreviewServer> contiki;

    bool ConnectWithState(State* state, bool auto_pong = true, bool wait_initial_sync = true)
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
        server_socket = server.nextPendingConnection();
        if (server_socket == nullptr) {
            return false;
        }
        contiki = std::make_unique<MockContikiPreviewServer>(server_socket, auto_pong, &server);
        if (wait_initial_sync && auto_pong && state != nullptr && !state->isBitmapMode()) {
            return QTest::qWaitFor(
                [this]() {
                    return !preview.isAwaitingPong()
                        && preview.queuedBytes() == 0U
                        && contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U);
                },
                3000);
        }
        return true;
    }
};

// Encodes a raw little-endian v2/v3 VC64CLIP header followed by `body`.
[[nodiscard]] QByteArray BuildRawClipEnvelope(
    const char magic8[8],
    uint32_t version,
    int32_t buffer_type,
    int32_t offset,
    int32_t block_size,
    int32_t skip,
    int32_t count,
    int32_t source_row_width,
    int32_t tile_width,
    int32_t tile_height,
    int32_t interleaved,
    const QByteArray& body)
{
    QByteArray encoded;
    QDataStream stream(&encoded, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.writeRawData(magic8, 8);
    stream << version
           << buffer_type
           << offset
           << block_size
           << skip
           << count
           << source_row_width
           << tile_width
           << tile_height
           << interleaved;
    if (!body.isEmpty()) {
        stream.writeRawData(body.constData(), static_cast<int>(body.size()));
    }
    return encoded;
}

// Encodes a raw little-endian v4 VC64CLIP header followed by `body`.
[[nodiscard]] QByteArray BuildRawClipEnvelopeV4(
    const char* magic8,
    uint32_t version,
    int32_t buffer_type,
    int32_t offset,
    int32_t block_size,
    int32_t skip,
    int32_t count,
    int32_t source_row_width,
    int32_t tile_width,
    int32_t tile_height,
    int32_t interleaved,
    uint8_t layout_mode,
    uint32_t tile_count,
    const QByteArray& body)
{
    QByteArray encoded;
    QDataStream stream(&encoded, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.writeRawData(magic8, 8);
    stream << version
           << buffer_type
           << offset
           << block_size
           << skip
           << count
           << source_row_width
           << tile_width
           << tile_height
           << interleaved
           << layout_mode
           << uint8_t { 0U }
           << uint8_t { 0U }
           << uint8_t { 0U }
           << tile_count;
    if (!body.isEmpty()) {
        stream.writeRawData(body.constData(), static_cast<int>(body.size()));
    }
    return encoded;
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
    void testAutoUpdaterGitHubReleaseJsonSanitizationAndSignals();
    void testAutoUpdaterLazyBackgroundWorkerThreadAndSafeTeardown();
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
    void testC64PreviewBuildersFormulaSheetAndOutOfBoundsFallback();
    void testC64PreviewColorRamArbitraryBeyond256TilesBoundsSafety();
    void testServerPreviewDisconnectWhileConnectingEmitsDisconnected();
    void testServerPreviewBytesUpdatedOverflowAndAbortTransportReentrancy();
    void testAutoUpdaterNetworkWorkerResponsesAndLimits();
    void testWave3ClipboardPreviewAndAutoUpdater();
    void testWave4AutoUpdaterTimeoutAndSanitizerLinearSpeed();
    void testAuditWave6AutoUpdaterVersionCompareAndPreviewAbort();
    void testPonytailAuditAutoUpdaterDomainPinningAndUserInfoRejection();
    void testClipboardCodecCrossModeBitmapTextCopyPaste();
    void testServerPreviewPerBankBitmapTextPauseResumeAndSameModeNoResync();
    void testWave3AServerPreviewSocketErrorWriteFailSingletonAndDedup();
    void testWave3AAutoUpdaterSanitizerUnclosedTagAndDelimiters();

private:
    QTemporaryDir temp_settings_dir_;
};

void TestClipboardAndNetwork::initTestCase()
{
    // Verify QTEST_GUILESS_MAIN instantiates QCoreApplication (never QGuiApplication / QApplication).
    QVERIFY(QCoreApplication::instance() != nullptr);
    QVERIFY(qobject_cast<QGuiApplication*>(QCoreApplication::instance()) == nullptr);

    QVERIFY(temp_settings_dir_.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, temp_settings_dir_.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp_settings_dir_.path());

    QCoreApplication::setOrganizationName(QStringLiteral("RetroMoeTestM3"));
    QCoreApplication::setApplicationName(QStringLiteral("VChar64HeadlessSuite4"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));

    qRegisterMetaType<UpdateInfo>();
}

void TestClipboardAndNetwork::cleanupTestCase()
{
    AutoUpdater::deleteInstance();
    ServerPreview::deleteInstance();

    // Enforce zero QSettings side effects across all vchar64_net operations.
    const QDir settings_dir(temp_settings_dir_.path());
    QVERIFY2(
        settings_dir.isEmpty(),
        qPrintable(QStringLiteral("Expected zero QSettings writes in %1, found: %2")
                .arg(temp_settings_dir_.path(), settings_dir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).join(QLatin1Char(',')))));
}

void TestClipboardAndNetwork::testClipboardCodecRoundTripsCharsTilesAndMap()
{
    QCOMPARE(
        QString::fromUtf8(ClipboardCodec::kMimeType),
        QStringLiteral("application/x-vchar64-clip-v2"));
    QCOMPARE(ClipboardCodec::kFormatVersion, 5U);

    // (A) CHARS round-trip (offset=5, blockSize=8, skip=8, count=4).
    {
        ClipboardPayload chars_payload;
        chars_payload.type = State::CopyRange::CHARS;
        chars_payload.offset = 5;
        chars_payload.blockSize = 8;
        chars_payload.skip = 8;
        chars_payload.count = 4;
        chars_payload.sourceRowWidth = 32;
        chars_payload.tileProperties = State::TileProperties { QSize(1, 1), 1 };
        for (size_t i = 0; i < chars_payload.charset.size(); ++i) {
            chars_payload.charset[i] = static_cast<uint8_t>((i * 29U + 7U) & 0xFFU);
        }
        chars_payload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
            chars_payload.tileColors[i] = static_cast<uint8_t>((i + 3U) & 0x0FU);
        }

        const QByteArray raw = ClipboardCodec::serialize(chars_payload);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(raw);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));

        const ClipboardPayload& decoded = decoded_result.value();
        QCOMPARE(decoded.type, State::CopyRange::CHARS);
        QCOMPARE(decoded.offset, 5);
        QCOMPARE(decoded.blockSize, 8);
        QCOMPARE(decoded.skip, 8);
        QCOMPARE(decoded.count, 4);
        QCOMPARE(decoded.sourceRowWidth, 32);
        QCOMPARE(decoded.tileProperties, chars_payload.tileProperties);
        QCOMPARE(decoded.charset, chars_payload.charset);
        QCOMPARE(decoded.tileColors, chars_payload.tileColors);
        QVERIFY(decoded.mapCells.empty());
        QVERIFY(decoded.mapColors.empty());
    }

    // (B) TILES round-trip (tile_width=3, tile_height=2, interleaved=42, non-black tileColors).
    {
        ClipboardPayload tiles_payload;
        tiles_payload.type = State::CopyRange::TILES;
        tiles_payload.offset = 2;
        tiles_payload.blockSize = 3;
        tiles_payload.skip = 5;
        tiles_payload.count = 4;
        tiles_payload.sourceRowWidth = 8;
        tiles_payload.tileProperties = State::TileProperties { QSize(3, 2), 42 };
        for (size_t i = 0; i < tiles_payload.charset.size(); ++i) {
            tiles_payload.charset[i] = static_cast<uint8_t>((255U - (i & 0xFFU)) ^ 0x5AU);
        }
        tiles_payload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t i = 0; i < State::kLegacyTileColorsCount; ++i) {
            tiles_payload.tileColors[i] = static_cast<uint8_t>(1U + (i % 15U));
        }

        const QByteArray raw = ClipboardCodec::serialize(tiles_payload);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(raw);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));

        const ClipboardPayload& decoded = decoded_result.value();
        QCOMPARE(decoded.type, State::CopyRange::TILES);
        QCOMPARE(decoded.offset, 2);
        QCOMPARE(decoded.blockSize, 3);
        QCOMPARE(decoded.skip, 5);
        QCOMPARE(decoded.count, 4);
        QCOMPARE(decoded.sourceRowWidth, 8);
        QCOMPARE(decoded.tileProperties.size, QSize(3, 2));
        QCOMPARE(decoded.tileProperties.interleaved, 42);
        QCOMPARE(decoded.charset, tiles_payload.charset);
        QCOMPARE(decoded.tileColors, tiles_payload.tileColors);
        QVERIFY(decoded.mapCells.empty());
        QVERIFY(decoded.mapColors.empty());
    }

    // (C) MAP round-trip (sourceRowWidth=12, blockSize=12, skip=28, count=5, 60 map bytes).
    {
        ClipboardPayload map_payload;
        map_payload.type = State::CopyRange::MAP;
        map_payload.offset = 0;
        map_payload.blockSize = 12;
        map_payload.skip = 28;
        map_payload.count = 5;
        map_payload.sourceRowWidth = 12;
        map_payload.tileProperties = State::TileProperties { QSize(2, 2), 1 };
        map_payload.mapCells.resize(200U);
        for (size_t i = 0; i < map_payload.mapCells.size(); ++i) {
            map_payload.mapCells[i] = static_cast<uint8_t>((i * 41U + 13U) & 0xFFU);
        }
        // Also test compact 60-byte contiguous selection (skip=0, offset=0, blockSize=12, count=5).
        ClipboardPayload compact_map_payload = map_payload;
        compact_map_payload.skip = 0;
        compact_map_payload.mapCells.resize(60U);
        for (size_t i = 0; i < compact_map_payload.mapCells.size(); ++i) {
            compact_map_payload.mapCells[i] = static_cast<uint8_t>((i * 17U + 9U) & 0xFFU);
        }

        for (const ClipboardPayload& candidate : { compact_map_payload, map_payload }) {
            const QByteArray raw = ClipboardCodec::serialize(candidate);
            const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(raw);
            QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));

            const ClipboardPayload& decoded = decoded_result.value();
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
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(raw);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
        const ClipboardPayload& decoded = decoded_result.value();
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

        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(ClipboardCodec::serialize(payload));
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
        QCOMPARE(decoded_result.value().mapCells, payload.mapCells);
        QVERIFY(decoded_result.value().mapColors.empty());
    }

    // 3. v2 backwards compatibility for MAP and CHARS payloads.
    {
        QByteArray v2_map_body;
        QDataStream map_stream(&v2_map_body, QIODevice::WriteOnly);
        map_stream.setByteOrder(QDataStream::LittleEndian);
        map_stream.setVersion(QDataStream::Qt_6_0);
        map_stream << static_cast<uint32_t>(4U);
        v2_map_body.append(QByteArray::fromHex("01020304"));
        const QByteArray v2_map = BuildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 2, 0, 2, 2, 1, 1, 1, v2_map_body);
        const vchar64::Result<ClipboardPayload> decoded_map = ClipboardCodec::deserialize(v2_map);
        QVERIFY2(decoded_map.isOk(), qPrintable(decoded_map.errorMessage()));
        QCOMPARE(decoded_map.value().mapCells, (State::MapBuffer { 1U, 2U, 3U, 4U }));
        QVERIFY(decoded_map.value().mapColors.empty());

        QByteArray v2_chars_body;
        QDataStream chars_stream(&v2_chars_body, QIODevice::WriteOnly);
        chars_stream.setByteOrder(QDataStream::LittleEndian);
        chars_stream.setVersion(QDataStream::Qt_6_0);
        chars_stream << static_cast<uint32_t>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount);
        v2_chars_body.append(QByteArray(State::CHAR_BUFFER_SIZE, '\x33'));
        v2_chars_body.append(QByteArray(State::kLegacyTileColorsCount, '\x07'));
        const QByteArray v2_chars = BuildRawClipEnvelope(
            kClipMagic, 2U, 0, 0, 4, 0, 1, 32, 1, 1, 1, v2_chars_body);
        const vchar64::Result<ClipboardPayload> decoded_chars = ClipboardCodec::deserialize(v2_chars);
        QVERIFY2(decoded_chars.isOk(), qPrintable(decoded_chars.errorMessage()));
        QVERIFY(decoded_chars.value().mapColors.empty());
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

    State::CopyRange selection { };
    selection.type = State::CopyRange::MAP;
    selection.offset = 1 * 5 + 1; // (1, 1)
    selection.blockSize = 3;
    selection.skip = 2;
    selection.count = 2;
    selection.sourceRowWidth = 5;

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
    QVERIFY(ClipboardCodec::fromStateSelection(state, selection).mapColors.empty());

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    QVERIFY(ClipboardCodec::fromStateSelection(state, selection).mapColors.empty());

    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    const ClipboardPayload per_char_payload = ClipboardCodec::fromStateSelection(state, selection);
    const std::vector<uint8_t> expected_colors = {
        colors[6],
        colors[7],
        colors[8],
        colors[11],
        colors[12],
        colors[13],
    };
    QCOMPARE(per_char_payload.mapColors, expected_colors);
}

void TestClipboardAndNetwork::testClipboardCodecV3MalformedAndTruncatedRejection()
{
    const auto make_map_envelope = [](uint32_t byte_count, const QByteArray& trailer) {
        QByteArray body;
        QDataStream body_stream(&body, QIODevice::WriteOnly);
        body_stream.setByteOrder(QDataStream::LittleEndian);
        body_stream.setVersion(QDataStream::Qt_6_0);
        body_stream << byte_count;
        body.append(QByteArray(static_cast<qsizetype>(byte_count), '\x11'));
        body.append(trailer);
        return BuildRawClipEnvelope(kClipMagic, 3U, 2, 0, 2, 0, 2, 2, 1, 1, 1, body);
    };

    // 1. Missing 4-byte color_bytes trailer.
    QVERIFY(!ClipboardCodec::deserialize(make_map_envelope(4U, QByteArray { })).isOk());

    // 2. color_bytes != 0 && color_bytes != byte_count.
    {
        QByteArray trailer;
        QDataStream trailer_stream(&trailer, QIODevice::WriteOnly);
        trailer_stream.setByteOrder(QDataStream::LittleEndian);
        trailer_stream.setVersion(QDataStream::Qt_6_0);
        trailer_stream << static_cast<uint32_t>(3U);
        trailer.append(QByteArray(3, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(make_map_envelope(4U, trailer)).isOk());
    }

    // 3. Truncated mapColors (color_bytes == 4, only 2 bytes present).
    {
        QByteArray trailer;
        QDataStream trailer_stream(&trailer, QIODevice::WriteOnly);
        trailer_stream.setByteOrder(QDataStream::LittleEndian);
        trailer_stream.setVersion(QDataStream::Qt_6_0);
        trailer_stream << static_cast<uint32_t>(4U);
        trailer.append(QByteArray(2, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(make_map_envelope(4U, trailer)).isOk());
    }

    // 4. Extra trailing bytes after mapColors.
    {
        QByteArray trailer;
        QDataStream trailer_stream(&trailer, QIODevice::WriteOnly);
        trailer_stream.setByteOrder(QDataStream::LittleEndian);
        trailer_stream.setVersion(QDataStream::Qt_6_0);
        trailer_stream << static_cast<uint32_t>(4U);
        trailer.append(QByteArray(5, '\x05'));
        QVERIFY(!ClipboardCodec::deserialize(make_map_envelope(4U, trailer)).isOk());
    }

    // 5. Extra trailing bytes on v3 CHARS/TILES.
    {
        QByteArray body;
        QDataStream body_stream(&body, QIODevice::WriteOnly);
        body_stream.setByteOrder(QDataStream::LittleEndian);
        body_stream.setVersion(QDataStream::Qt_6_0);
        body_stream << static_cast<uint32_t>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount);
        body.append(QByteArray(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount, '\x22'));
        body.append('\x00');
        const QByteArray extra_chars = BuildRawClipEnvelope(
            kClipMagic, 3U, 0, 0, 4, 0, 1, 32, 1, 1, 1, body);
        QVERIFY(!ClipboardCodec::deserialize(extra_chars).isOk());
    }
}

void TestClipboardAndNetwork::testCutAndPasteCommandsDualPlaneUndoRedo()
{
    State state(QString(), QSize(6, 4));
    const State::MapBuffer map0_tiles(24U, 0x05U);
    const State::ColorMapBuffer map0_colors(24U, 0x03U);
    State::MapBuffer map1_tiles(24U, 0x40U);
    State::ColorMapBuffer map1_colors(24U, 0x09U);
    for (size_t i = 0U; i < 24U; ++i) {
        map1_tiles[i] = static_cast<uint16_t>(0x40U + i);
        map1_colors[i] = static_cast<uint8_t>((i + 1U) & 0x0FU);
    }
    QVERIFY(state.replaceMaps(QSize(6, 4), { map0_tiles, map1_tiles }, { map0_colors, map1_colors }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.clearUndoStack();

    // 1. Cross-map paste with mapColors from Map 1 (1,1) 2x2 onto Map 0 (2,1).
    State::CopyRange selection { };
    selection.type = State::CopyRange::MAP;
    selection.offset = 1 * 6 + 1;
    selection.blockSize = 2;
    selection.skip = 4;
    selection.count = 2;
    selection.sourceRowWidth = 6;
    state.setMapIndex(1);
    const ClipboardPayload clip = ClipboardCodec::fromStateSelection(state, selection);
    QCOMPARE(clip.mapColors.size(), static_cast<size_t>(4));

    state.setMapIndex(0);
    state.paste(1 * 6 + 2, clip);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), static_cast<int>(map1_tiles[7]));
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(map1_colors[7]));
    QCOMPARE(state.getColorFromMap(0, QPoint(3, 2)), static_cast<int>(map1_colors[14]));
    QCOMPARE(state.getColorFromMap(0, QPoint(0, 0)), 3);

    // Undo/redo restores both planes cleanly.
    state.undo();
    QCOMPARE(state.mapAt(0), map0_tiles);
    QCOMPARE(state.colorMapAt(0), map0_colors);
    state.redo();
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(map1_colors[7]));

    // 2. Tile-only paste (empty mapColors) leaves target _colorMaps untouched.
    const State::ColorMapBuffer colors_before_tile_only = state.colorMapAt(0);
    ClipboardPayload tile_only_clip = clip;
    tile_only_clip.mapColors.clear();
    state.paste(0, tile_only_clip);
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(0, 0)), static_cast<int>(map1_tiles[7]));
    QCOMPARE(state.colorMapAt(0), colors_before_tile_only);

    // 3. CutCommand in PER_CHAR clears tiles to 0U and resets colors to TILE_COLORS_DEFAULT.
    const State::MapBuffer tiles_before_cut = state.mapAt(0);
    const State::ColorMapBuffer colors_before_cut = state.colorMapAt(0);
    State::CopyRange cut_selection { };
    cut_selection.type = State::CopyRange::MAP;
    cut_selection.offset = 1 * 6 + 2;
    cut_selection.blockSize = 2;
    cut_selection.skip = 4;
    cut_selection.count = 2;
    cut_selection.sourceRowWidth = 6;
    state.cut(cut_selection);
    for (int y = 1; y <= 2; ++y) {
        for (int x = 2; x <= 3; ++x) {
            QCOMPARE(state.getTileIndexFromMap(0, QPoint(x, y)), 0);
            QCOMPARE(state.getColorFromMap(0, QPoint(x, y)), static_cast<int>(State::TILE_COLORS_DEFAULT));
        }
    }
    state.undo();
    QCOMPARE(state.mapAt(0), tiles_before_cut);
    QCOMPARE(state.colorMapAt(0), colors_before_cut);
    state.redo();
    QCOMPARE(state.getTileIndexFromMap(0, QPoint(2, 1)), 0);
    QCOMPARE(state.getColorFromMap(0, QPoint(2, 1)), static_cast<int>(State::TILE_COLORS_DEFAULT));
}

void TestClipboardAndNetwork::testC64PreviewColorRamInPerCharMode()
{
    State state;
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_FOREGROUND, 7U); // Yellow
    for (int tile_index = 0; tile_index < State::TILE_COLORS_BUFFER_SIZE; ++tile_index) {
        state.setTileColorDirect(tile_index, 2U); // Stale PER_TILE Red must be ignored
    }

    static constexpr std::array<QSize, 4> kTileSizes = {
        QSize(1, 1),
        QSize(2, 2),
        QSize(7, 4),
        QSize(7, 7),
    };
    for (const QSize& tile_size : kTileSizes) {
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { tile_size, 1 }));
        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
        QCOMPARE(color_ram.size(), static_cast<size_t>(1000));
        for (size_t cell_index = 0U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(color_ram[cell_index], static_cast<uint8_t>(7U));
        }
    }
}

void TestClipboardAndNetwork::testClipboardCodecAdversarialFuzzRejection()
{
    const QByteArray dummy_chars_body(
        static_cast<qsizetype>(State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount),
        '\x11');

    // (1) Empty buffer.
    QVERIFY(!ClipboardCodec::deserialize(QByteArray { }).isOk());

    // (2) Raw sizeof(State::CopyRange) C-struct bytes.
    {
        State::CopyRange legacy_struct { };
        legacy_struct.offset = 0;
        legacy_struct.blockSize = 8;
        legacy_struct.count = 1;
        legacy_struct.type = State::CopyRange::CHARS;
        legacy_struct.tileProperties = State::TileProperties { QSize(1, 1), 1 };
        QByteArray raw_struct(reinterpret_cast<const char*>(&legacy_struct), sizeof(legacy_struct));
        QVERIFY(!ClipboardCodec::deserialize(raw_struct).isOk());
    }

    // (3) Bad magic "VC64NOPE".
    {
        static constexpr char kBadMagic[8] = { 'V', 'C', '6', '4', 'N', 'O', 'P', 'E' };
        const QByteArray bad = BuildRawClipEnvelope(
            kBadMagic, 2U, 0, 0, 1, 0, 1, 32, 1, 1, 1, dummy_chars_body);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (4) Unsupported versions 1 and 99.
    for (uint32_t bad_version : { 1U, 99U }) {
        const QByteArray bad = BuildRawClipEnvelope(
            kClipMagic, bad_version, 0, 0, 1, 0, 1, 32, 1, 1, 1, dummy_chars_body);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (5) Out-of-range BufferType = 77 and -1.
    for (int32_t bad_type : { 77, -1 }) {
        const QByteArray bad = BuildRawClipEnvelope(
            kClipMagic, 2U, bad_type, 0, 1, 0, 1, 32, 1, 1, 1, dummy_chars_body);
        QVERIFY(!ClipboardCodec::deserialize(bad).isOk());
    }

    // (6) Negative offset = -1, blockSize = -4, skip = -1, count = INT_MIN.
    {
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 0, -1, 1, 0, 1, 32, 1, 1, 1, dummy_chars_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 0, 0, -4, 0, 1, 32, 1, 1, 1, dummy_chars_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 0, 0, 1, -1, 1, 32, 1, 1, 1, dummy_chars_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 0, 0, 1, 0, INT_MIN, 32, 1, 1, 1, dummy_chars_body))
                .isOk());
    }

    // (7) Invalid tile dimensions: (width=0, height=2), (width=33, height=33), and bad interleaved.
    {
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 1, 0, 1, 0, 1, 8, 0, 2, 1, dummy_chars_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(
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
                dummy_chars_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelope(kClipMagic, 2U, 1, 0, 1, 0, 1, 8, 2, 2, 0, dummy_chars_body))
                .isOk());
    }

    // (8) Integer-overflowing MAP dimensions: blockSize = 65536, count = 65536 (4 GiB > kMaxMapCells).
    {
        QByteArray map_body;
        QDataStream body_stream(&map_body, QIODevice::WriteOnly);
        body_stream.setByteOrder(QDataStream::LittleEndian);
        body_stream.setVersion(QDataStream::Qt_6_0);
        body_stream << static_cast<uint32_t>(64U);
        map_body.append(QByteArray(64, '\x00'));

        const QByteArray huge_span = BuildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 65536, 0, 65536, 65536, 1, 1, 1, map_body);
        QVERIFY(!ClipboardCodec::deserialize(huge_span).isOk());

        // Also test declared map size > 16 MiB cap before allocation.
        QByteArray huge_declared_body;
        QDataStream huge_body_stream(&huge_declared_body, QIODevice::WriteOnly);
        huge_body_stream.setByteOrder(QDataStream::LittleEndian);
        huge_body_stream.setVersion(QDataStream::Qt_6_0);
        huge_body_stream << static_cast<uint32_t>(20U * 1024U * 1024U);
        huge_declared_body.append(QByteArray(64, '\x00'));

        const QByteArray huge_declared = BuildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 1, 0, 1, 1, 1, 1, 1, huge_declared_body);
        QVERIFY(!ClipboardCodec::deserialize(huge_declared).isOk());
    }

    // (9) Truncated payload (declared = 2048, actual = 64 bytes).
    {
        QByteArray truncated_map_body;
        QDataStream truncated_stream(&truncated_map_body, QIODevice::WriteOnly);
        truncated_stream.setByteOrder(QDataStream::LittleEndian);
        truncated_stream.setVersion(QDataStream::Qt_6_0);
        truncated_stream << static_cast<uint32_t>(2048U);
        truncated_map_body.append(QByteArray(64, '\x2A'));

        const QByteArray truncated_map = BuildRawClipEnvelope(
            kClipMagic, 2U, 2, 0, 32, 0, 64, 32, 1, 1, 1, truncated_map_body);
        QVERIFY(!ClipboardCodec::deserialize(truncated_map).isOk());

        const QByteArray truncated_chars = BuildRawClipEnvelope(
            kClipMagic, 2U, 0, 0, 8, 0, 1, 32, 1, 1, 1, QByteArray(64, '\x2A'));
        QVERIFY(!ClipboardCodec::deserialize(truncated_chars).isOk());
    }

    // (10) Deterministic PRNG fuzz buffers (0..512 bytes, 500 iterations).
    {
        std::mt19937 rng(0x56433634U);
        std::uniform_int_distribution<int> length_dist(0, 512);
        std::uniform_int_distribution<int> byte_dist(0, 255);

        for (int iteration = 0; iteration < 500; ++iteration) {
            const int length = length_dist(rng);
            QByteArray fuzz(length, '\0');
            for (int byte_index = 0; byte_index < length; ++byte_index) {
                fuzz[byte_index] = static_cast<char>(static_cast<uint8_t>(byte_dist(rng)));
            }
            const vchar64::Result<ClipboardPayload> fuzz_result = ClipboardCodec::deserialize(fuzz);
            QVERIFY(!fuzz_result.isOk());
        }
    }
}

void TestClipboardAndNetwork::testC64PreviewBuildersAll64TileSizesAnd7x4_7x7Regressions()
{
    State state;

    // Sweep all 64 tile sizes (1x1..8x8) x interleaved in {1, maxTiles} x {GLOBAL, PER_TILE}.
    for (int tile_width = 1; tile_width <= 8; ++tile_width) {
        for (int tile_height = 1; tile_height <= 8; ++tile_height) {
            const int max_interleaved = std::min(256 / (tile_width * tile_height), State::kMaxInterleaved);
            const std::array<int, 2> interleaves { 1, max_interleaved };

            for (const int interleaved : interleaves) {
                const State::TileProperties tile_properties { QSize(tile_width, tile_height), interleaved };
                QVERIFY(state.setTilePropertiesDirect(tile_properties));

                // (1) FOREGROUND_COLOR_GLOBAL (pen = 3).
                state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
                state.setPenColorDirect(State::PEN_FOREGROUND, 3U);

                const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(state);
                const vchar64::C64ScreenBuffer global_colors = vchar64::buildC64PreviewColorRam(state);
                QCOMPARE(screen.size(), 1000U);
                QCOMPARE(global_colors.size(), 1000U);

                // Rows 0..7: cols 0..31 == 0..255, cols 32..39 == 0x20.
                for (int row = 0; row < 8; ++row) {
                    for (int col = 0; col < 32; ++col) {
                        const size_t cell_index = static_cast<size_t>(row * 40 + col);
                        QCOMPARE(screen[cell_index], static_cast<uint8_t>(row * 32 + col));
                    }
                    for (int col = 32; col < 40; ++col) {
                        const size_t cell_index = static_cast<size_t>(row * 40 + col);
                        QCOMPARE(screen[cell_index], static_cast<uint8_t>(0x20U));
                    }
                }

                // Rows 8..11 ([320..480)): all 0x20.
                for (size_t cell_index = 320U; cell_index < 480U; ++cell_index) {
                    QCOMPARE(screen[cell_index], static_cast<uint8_t>(0x20U));
                }

                for (size_t cell_index = 0; cell_index < 1000U; ++cell_index) {
                    QCOMPARE(global_colors[cell_index], static_cast<uint8_t>(3U));
                }

                // (2) FOREGROUND_COLOR_PER_TILE with high-nibble bits set before State masking.
                state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
                for (int tile_index = 0; tile_index < State::TILE_COLORS_BUFFER_SIZE; ++tile_index) {
                    state.setTileColorDirect(tile_index, static_cast<uint8_t>((static_cast<unsigned int>(tile_index) % 16U) | 0xF0U));
                }

                const vchar64::C64ScreenBuffer per_tile_colors = vchar64::buildC64PreviewColorRam(state);
                for (size_t cell_index = 0; cell_index < 1000U; ++cell_index) {
                    QVERIFY(per_tile_colors[cell_index] <= 0x0FU);
                }
            }
        }
    }

    // Explicit regression check #1: 7x4 tiles (9 tiles = 4 + 4 + 1 across rows 12..23).
    {
        const State::TileProperties tile_properties_7x4 { QSize(7, 4), 1 };
        const vchar64::C64ScreenBuffer screen_7x4 = vchar64::buildC64PreviewScreen(tile_properties_7x4);

        // Tile #0 starts at row 12, col 0 -> char 0; Tile #3 at row 12, col 21 -> char 84.
        QCOMPARE(screen_7x4[12U * 40U + 0U], static_cast<uint8_t>(0U));
        QCOMPARE(screen_7x4[12U * 40U + 21U], static_cast<uint8_t>(3U * 28U));
        // Cols 28..39 in rows 12..19 remain 0x20 because 28 + 7 = 35 > 32 wraps to col 0.
        for (int row = 12; row < 20; ++row) {
            for (int col = 28; col < 40; ++col) {
                QCOMPARE(screen_7x4[static_cast<size_t>(row * 40 + col)], static_cast<uint8_t>(0x20U));
            }
        }
        // Tile #8 (9th tile) lands at row 20..23, cols 0..6 (chars 224..251).
        QCOMPARE(screen_7x4[20U * 40U + 0U], static_cast<uint8_t>(8U * 28U));
        QCOMPARE(screen_7x4[23U * 40U + 6U], static_cast<uint8_t>(8U * 28U + 27U));
        for (int row = 20; row <= 23; ++row) {
            for (int col = 7; col < 40; ++col) {
                QCOMPARE(screen_7x4[static_cast<size_t>(row * 40 + col)], static_cast<uint8_t>(0x20U));
            }
        }
        // Row 24 ([960..1000)) untouched (0x20).
        for (size_t cell_index = 960U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(screen_7x4[cell_index], static_cast<uint8_t>(0x20U));
        }
    }

    // Explicit regression check #2: 7x7 tiles (5 tiles exist, 4 fit in rows 12..18;
    // tile #4 at row 19 has 19 + 7 = 26 > 25 and is rejected whole without partial writes).
    {
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(7, 7), 1 }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        for (int tile_index = 0; tile_index < 5; ++tile_index) {
            state.setTileColorDirect(tile_index, static_cast<uint8_t>(tile_index + 1));
        }

        const vchar64::C64ScreenBuffer screen_7x7 = vchar64::buildC64PreviewScreen(state);
        const vchar64::C64ScreenBuffer color_7x7 = vchar64::buildC64PreviewColorRam(state);

        // Tiles 0..3 occupy rows 12..18, cols 0..27.
        QCOMPARE(screen_7x7[12U * 40U + 0U], static_cast<uint8_t>(0U));
        QCOMPARE(screen_7x7[18U * 40U + 27U], static_cast<uint8_t>(3U * 49U + 48U));
        QCOMPARE(color_7x7[12U * 40U + 0U], static_cast<uint8_t>(1U));
        QCOMPARE(color_7x7[18U * 40U + 27U], static_cast<uint8_t>(4U));

        // Rows 19..24 ([760..1000)) must have zero partial tile glyphs (all 0x20, default color 0x08).
        for (size_t cell_index = 760U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(screen_7x7[cell_index], static_cast<uint8_t>(0x20U));
            QCOMPARE(color_7x7[cell_index], static_cast<uint8_t>(0x08U));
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

    State::CharsetBuffer custom_charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < custom_charset.size(); ++i) {
        custom_charset[i] = static_cast<uint8_t>((i * 19U + 5U) & 0xFFU);
    }
    state.setCharsetBytes(custom_charset.data(), custom_charset.size());
    for (int tile_index = 0; tile_index < 64; ++tile_index) {
        state.setTileColorDirect(tile_index, static_cast<uint8_t>((tile_index + 2) & 0x0F));
    }

    ServerPreview preview;
    preview.setActiveState(&state);
    QCOMPARE(preview.activeState(), &state);

    QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
    QSignalSpy error_spy(&preview, &ServerPreview::previewError);

    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());

    QTRY_VERIFY(server.hasPendingConnections());
    QTcpSocket* const server_socket = server.nextPendingConnection();
    QVERIFY(server_socket != nullptr);
    QTRY_COMPARE(connected_spy.count(), 1);
    QCOMPARE(error_spy.count(), 0);
    QVERIFY(preview.isConnected());

    // First window must pause after 128-char TYPE_SET_CHARS (1,027 B) + 2B TYPE_PING = 1,029 bytes.
    QTRY_COMPARE(server_socket->bytesAvailable(), 1029);
    QVERIFY(preview.isAwaitingPong());

    MockContikiPreviewServer contiki(server_socket, /*auto_pong=*/false);
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QCOMPARE(contiki.packets().size(), 2U);
    QCOMPARE(contiki.max_observed_window_bytes(), 1029);

    const ParsedWirePacket& chunk0 = contiki.packets()[0];
    QCOMPARE(chunk0.type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(chunk0.address_or_index, static_cast<uint16_t>(0U));
    QCOMPARE(chunk0.count, static_cast<uint16_t>(128U));
    QCOMPARE(chunk0.payload.size(), 1024);
    QCOMPARE(
        std::memcmp(chunk0.payload.constData(), custom_charset.data(), 1024U),
        0);

    const ParsedWirePacket& ping0 = contiki.packets()[1];
    QCOMPARE(ping0.type, static_cast<uint8_t>(TYPE_PING));
    QCOMPARE(contiki.pending_pong_tokens().size(), 1U);

    // Enable auto-PONG and verify the rest of the initial sync drains within <= 1,400B windows.
    contiki.SetAutoPong(true);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY2(
        contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE,
        qPrintable(QStringLiteral("Window exceeded 1,400B: %1").arg(contiki.max_observed_window_bytes())));

    bool saw_second_chars_chunk = false;
    bool saw_screen_slice_a5e0 = false;
    bool saw_color_slice_d9e0 = false;

    const vchar64::C64ScreenBuffer expected_screen = vchar64::buildC64PreviewScreen(state);
    const vchar64::C64ScreenBuffer expected_color_ram = vchar64::buildC64PreviewColorRam(state);

    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && packet.address_or_index == 128U
            && packet.count == 128U) {
            saw_second_chars_chunk = true;
            QCOMPARE(packet.payload.size(), 1024);
            QCOMPARE(
                std::memcmp(packet.payload.constData(), custom_charset.data() + 1024U, 1024U),
                0);
        } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM)
            && packet.address_or_index == 0xA5E0U
            && packet.count == 520U) {
            saw_screen_slice_a5e0 = true;
            QCOMPARE(
                std::memcmp(packet.payload.constData(), expected_screen.data() + 480U, 520U),
                0);
        } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM)
            && packet.address_or_index == 0xD9E0U
            && packet.count == 520U) {
            saw_color_slice_d9e0 = true;
            QCOMPARE(
                std::memcmp(packet.payload.constData(), expected_color_ram.data() + 480U, 520U),
                0);
        }
    }

    QVERIFY(saw_second_chars_chunk);
    QVERIFY(saw_screen_slice_a5e0);
    QVERIFY(saw_color_slice_d9e0);

    // Also verify active-document switching via setActiveState(&state_b) detaches old state cleanly.
    // Note: because 1,054 unacknowledged bytes from Window #3 are still in flight, ServerPreview
    // rightly emits a 2-byte TYPE_PING barrier before state_b's 1,027-byte TYPE_SET_CHARS chunk 0.
    contiki.ClearRecordedPackets();
    State state_b;
    const uint8_t sentinel_b = 0xA5U;
    state_b.setCharsetBytes(&sentinel_b, 1U);
    preview.setActiveState(&state_b);

    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool saw_state_b_chars = false;
    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && packet.address_or_index == 0U
            && packet.count == 128U) {
            saw_state_b_chars = true;
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(0)), sentinel_b);
        }
    }
    QVERIFY(saw_state_b_chars);

    contiki.ClearRecordedPackets();
    state.setColorForPen(State::PEN_BACKGROUND, 3);
    // TCP ordering fence on active state_b: if detached `state` emitted any wire
    // bytes, they would arrive ahead of state_b's $D021 poke.
    state_b.setColorForPen(State::PEN_BACKGROUND, 11);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    // PEN_BACKGROUND emits exactly $D020 (border) and $D021 (background); zero packets from detached `state`.
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(2U));
    QCOMPARE(contiki.packets()[0].address_or_index, static_cast<uint16_t>(0xD020U));
    QCOMPARE(contiki.packets()[0].value_or_token, static_cast<uint8_t>(11U));
    QCOMPARE(contiki.packets()[1].address_or_index, static_cast<uint16_t>(0xD021U));
    QCOMPARE(contiki.packets()[1].value_or_token, static_cast<uint8_t>(11U));

    QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);
    preview.disconnectPreview();
    QTRY_COMPARE(disconnected_spy.count(), 1);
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
    QVERIFY(harness.ConnectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;
    contiki.ClearRecordedPackets();

    // (1) PEN_BACKGROUND (2), PEN_MULTICOLOR1 (5), PEN_MULTICOLOR2 (7), PEN_FOREGROUND (14).
    state.setColorForPen(State::PEN_BACKGROUND, 2);
    state.setColorForPen(State::PEN_MULTICOLOR1, 5);
    state.setColorForPen(State::PEN_MULTICOLOR2, 7);
    state.setColorForPen(State::PEN_FOREGROUND, 14);

    // (2) Toggle Multicolor ON -> pokes 0xD016 with 0x18.
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);

    // (3) Change TileProperties from 1x1 to 7x4 -> 520-byte TYPE_SET_MEM to 0xA5E0.
    state.setTileProperties(State::TileProperties { QSize(7, 4), 1 });

    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool saw_d020_bg = false;
    bool saw_d021_bg = false;
    bool saw_d022_mc1 = false;
    bool saw_d023_mc2 = false;
    bool saw_d800_fill_1000_le = false;
    bool saw_d016_multicolor = false;
    bool saw_a5e0_tile_props_7x4 = false;

    const QByteArray expected_poke_d020("\x05\x20\xD0\x02", 4);
    const QByteArray expected_poke_d021("\x05\x21\xD0\x02", 4);
    const QByteArray expected_fill_d800("\x06\x00\xD8\x0E\xE8\x03", 6);
    const vchar64::C64ScreenBuffer expected_7x4_screen = vchar64::buildC64PreviewScreen(state);

    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_POKE)) {
            if (packet.address_or_index == 0xD020U && packet.value_or_token == 2U) {
                QCOMPARE(packet.raw_frame, expected_poke_d020);
                saw_d020_bg = true;
            } else if (packet.address_or_index == 0xD021U && packet.value_or_token == 2U) {
                QCOMPARE(packet.raw_frame, expected_poke_d021);
                saw_d021_bg = true;
            } else if (packet.address_or_index == 0xD022U && packet.value_or_token == 5U) {
                saw_d022_mc1 = true;
            } else if (packet.address_or_index == 0xD023U && packet.value_or_token == 7U) {
                saw_d023_mc2 = true;
            } else if (packet.address_or_index == 0xD016U && packet.value_or_token == 0x18U) {
                saw_d016_multicolor = true;
            }
        } else if (packet.type == static_cast<uint8_t>(TYPE_FILL)) {
            if (packet.address_or_index == 0xD800U && packet.value_or_token == 14U && packet.count == 1000U) {
                QCOMPARE(packet.raw_frame, expected_fill_d800);
                saw_d800_fill_1000_le = true;
            }
        } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM)) {
            if (packet.address_or_index == 0xA5E0U && packet.count == 520U) {
                QCOMPARE(static_cast<uint8_t>(packet.raw_frame.at(1)), static_cast<uint8_t>(0xE0U));
                QCOMPARE(static_cast<uint8_t>(packet.raw_frame.at(2)), static_cast<uint8_t>(0xA5U));
                QCOMPARE(static_cast<uint8_t>(packet.raw_frame.at(3)), static_cast<uint8_t>(0x08U));
                QCOMPARE(static_cast<uint8_t>(packet.raw_frame.at(4)), static_cast<uint8_t>(0x02U));
                saw_a5e0_tile_props_7x4 = true;
                QCOMPARE(
                    std::memcmp(packet.payload.constData(), expected_7x4_screen.data() + 480U, 520U),
                    0);
            }
        }
    }

    QVERIFY(saw_d020_bg);
    QVERIFY(saw_d021_bg);
    QVERIFY(saw_d022_mc1);
    QVERIFY(saw_d023_mc2);
    QVERIFY(saw_d800_fill_1000_le);
    QVERIFY(saw_d016_multicolor);
    QVERIFY(saw_a5e0_tile_props_7x4);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testServerPreview256KiBStalledModemBackpressureCoalescing()
{
    State state;
    LoopbackPreviewHarness harness;
    QVERIFY(harness.ConnectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;

    // Simulate stalled C64 Wi-Fi modem: withhold TYPE_PONG while firing 600 charsetUpdated() mutations (> 1.2 MiB).
    contiki.ClearRecordedPackets();
    contiki.SetAutoPong(false);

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

    // Clear initial stalled packet #1 so we observe only the coalesced full sync sent after PONG recovery.
    contiki.ClearRecordedPackets();
    contiki.SetAutoPong(true);

    QTRY_VERIFY(!preview.isAwaitingPong() && !preview.isFullSyncPending() && preview.queuedBytes() == 0U);
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    bool saw_coalesced_sentinel_0x99 = false;
    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)
            && packet.address_or_index == 0U
            && packet.count == 128U
            && !packet.payload.isEmpty()
            && static_cast<uint8_t>(packet.payload.at(0)) == 0x99U) {
            saw_coalesced_sentinel_0x99 = true;
        }
    }
    QVERIFY(saw_coalesced_sentinel_0x99);

    // Disconnect and reconnect to confirm clean state reset and zero memory leaks under ASan.
    QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);
    preview.disconnectPreview();
    QTRY_COMPARE(disconnected_spy.count(), 1);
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

    State::CharsetBuffer custom_charset = State::makeDefaultCharsetBuffer();
    for (size_t i = 0; i < custom_charset.size(); ++i) {
        custom_charset[i] = static_cast<uint8_t>((i * 13U + 3U) & 0xFFU);
    }
    state.setCharsetBytes(custom_charset.data(), custom_charset.size());

    LoopbackPreviewHarness harness;
    QVERIFY(harness.ConnectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    // Initial ECM sync must transmit only 64 chars (512 bytes) and poke $D024, $D016=0x08 before $D011=0x5B.
    int set_chars_count = 0;
    bool saw_64_char_sync = false;
    bool saw_d024_poke = false;
    int d016_initial_index = -1;
    int d011_initial_index = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& packet = contiki.packets()[i];
        if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)) {
            ++set_chars_count;
            if (packet.address_or_index == 0U && packet.count == 64U) {
                saw_64_char_sync = true;
                QCOMPARE(packet.payload.size(), 512);
                QCOMPARE(
                    std::memcmp(packet.payload.constData(), custom_charset.data(), 512U),
                    0);
            }
        } else if (packet.type == static_cast<uint8_t>(TYPE_POKE)) {
            if (packet.address_or_index == 0xD024U && packet.value_or_token == 7U) {
                saw_d024_poke = true;
            } else if (packet.address_or_index == 0xD016U && packet.value_or_token == 0x08U) {
                d016_initial_index = static_cast<int>(i);
            } else if (packet.address_or_index == 0xD011U && packet.value_or_token == 0x5BU) {
                d011_initial_index = static_cast<int>(i);
            }
        }
    }
    QCOMPARE(set_chars_count, 1);
    QVERIFY(saw_64_char_sync);
    QVERIFY(saw_d024_poke);
    QVERIFY(d016_initial_index >= 0);
    QVERIFY(d011_initial_index > d016_initial_index);

    // Transition ECM -> MULTICOLOR: $D011=0x1B must arrive strictly before $D016=0x18 (zero duplicates).
    contiki.ClearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));

    int d011_count = 0;
    int d016_count = 0;
    int d011_index = -1;
    int d016_index = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& packet = contiki.packets()[i];
        if (packet.type == static_cast<uint8_t>(TYPE_POKE) && packet.address_or_index == 0xD011U) {
            ++d011_count;
            QCOMPARE(packet.value_or_token, static_cast<uint8_t>(0x1BU));
            d011_index = static_cast<int>(i);
        } else if (packet.type == static_cast<uint8_t>(TYPE_POKE) && packet.address_or_index == 0xD016U) {
            ++d016_count;
            QCOMPARE(packet.value_or_token, static_cast<uint8_t>(0x18U));
            d016_index = static_cast<int>(i);
        }
    }
    QCOMPARE(d011_count, 1);
    QCOMPARE(d016_count, 1);
    QVERIFY(d011_index >= 0);
    QVERIFY(d016_index > d011_index);

    // Transition MULTICOLOR -> ECM: $D016=0x08 must arrive strictly before $D011=0x5B (zero duplicates).
    contiki.ClearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));

    d011_count = 0;
    d016_count = 0;
    d011_index = -1;
    d016_index = -1;
    for (size_t i = 0; i < contiki.packets().size(); ++i) {
        const ParsedWirePacket& packet = contiki.packets()[i];
        if (packet.type == static_cast<uint8_t>(TYPE_POKE) && packet.address_or_index == 0xD016U) {
            ++d016_count;
            QCOMPARE(packet.value_or_token, static_cast<uint8_t>(0x08U));
            d016_index = static_cast<int>(i);
        } else if (packet.type == static_cast<uint8_t>(TYPE_POKE) && packet.address_or_index == 0xD011U) {
            ++d011_count;
            QCOMPARE(packet.value_or_token, static_cast<uint8_t>(0x5BU));
            d011_index = static_cast<int>(i);
        }
    }
    QCOMPARE(d016_count, 1);
    QCOMPARE(d011_count, 1);
    QVERIFY(d016_index >= 0);
    QVERIFY(d011_index > d016_index);

    // Color RAM bit-3 crossing (< 8 -> >= 8) in Multicolor mode must not emit spurious $D011/$D016 pokes.
    contiki.ClearRecordedPackets();
    state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    state.setTileColorDirect(0, 3U);
    contiki.ClearRecordedPackets();
    state.setColorForPen(State::PEN_FOREGROUND, 12, 0);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U));
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));

    // Live PEN_BACKGROUND3 ($D024) poke.
    contiki.ClearRecordedPackets();
    state.setColorForPen(State::PEN_BACKGROUND3, 13);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD024U));

    bool saw_d024_update = false;
    const QByteArray expected_poke_d024("\x05\x24\xD0\x0D", 4);
    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_POKE) && packet.address_or_index == 0xD024U) {
            QCOMPARE(packet.value_or_token, static_cast<uint8_t>(13U));
            QCOMPARE(packet.raw_frame, expected_poke_d024);
            saw_d024_update = true;
        }
    }
    QVERIFY(saw_d024_update);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testServerPreviewEcmTileUpdatedDedupAndBytesUpdatedClamping()
{
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (int glyph = 0; glyph < State::ECM_CHAR_COUNT; ++glyph) {
        std::fill_n(charset.data() + static_cast<size_t>(glyph) * 8U, 8U, static_cast<uint8_t>(glyph + 0x10));
    }
    state.setCharsetBytes(charset.data(), charset.size());

    LoopbackPreviewHarness harness;
    QVERIFY(harness.ConnectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& contiki = *harness.contiki;

    // (1) Single aliased tileUpdated(65) emits TYPE_SET_CHAR for glyph 1 (65 & 0x3F), never 65.
    contiki.ClearRecordedPackets();
    preview.tileUpdated(65);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 1U));
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 65U));
    {
        int set_char_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++set_char_count;
                QCOMPARE(packet.address_or_index, static_cast<uint16_t>(1U));
                QCOMPARE(
                    std::memcmp(packet.payload.constData(), state.getCharAtIndex(1), 8U),
                    0);
            }
        }
        QCOMPARE(set_char_count, 1);
    }

    // (2) Bank-crossing 3x3 tile 7 (logical chars 63..71 -> physical glyphs {63, 0..7}).
    state.setTileProperties(State::TileProperties { QSize(3, 3), 1 });
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    contiki.ClearRecordedPackets();

    preview.tileUpdated(7);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHAR), 7U));
    {
        std::set<uint16_t> emitted_chars;
        int set_char_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++set_char_count;
                QVERIFY(packet.address_or_index < static_cast<uint16_t>(State::ECM_CHAR_COUNT));
                emitted_chars.insert(packet.address_or_index);
            }
        }
        const std::set<uint16_t> expected_chars { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 63U };
        QCOMPARE(set_char_count, 9);
        QCOMPARE(emitted_chars, expected_chars);
    }

    // (3) Self-aliased 2x2 interleaved=64 tile 0 (0, 64, 128, 192 -> all glyph 0): deduplicated to 1 packet.
    state.setTileProperties(State::TileProperties { QSize(2, 2), 64 });
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    contiki.ClearRecordedPackets();

    preview.tileUpdated(0);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        int set_char_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++set_char_count;
                QCOMPARE(packet.address_or_index, static_cast<uint16_t>(0U));
            }
        }
        QCOMPARE(set_char_count, 1);
    }

    // (4) bytesUpdated(pos, count) clamps at 512 (ECM_CHAR_BUFFER_SIZE) and early-returns for pos >= 512.
    contiki.ClearRecordedPackets();
    preview.bytesUpdated(510, 8);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 63U));
    {
        int set_chars_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)) {
                ++set_chars_count;
                QCOMPARE(packet.address_or_index, static_cast<uint16_t>(63U));
                QCOMPARE(packet.count, static_cast<uint16_t>(1U));
            }
        }
        QCOMPARE(set_chars_count, 1);
    }

    contiki.ClearRecordedPackets();
    preview.bytesUpdated(512, 8);
    preview.bytesUpdated(600, 16);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    // Only the two PEN_BACKGROUND fence pokes ($D020/$D021) arrived; zero SET_CHAR(S).
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(2U));
    QCOMPARE(contiki.packets()[0].type, static_cast<uint8_t>(TYPE_POKE));
    QCOMPARE(contiki.packets()[1].type, static_cast<uint8_t>(TYPE_POKE));

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testAutoUpdaterOfflineHttpsSchemeEnforcement()
{
    const QUrl default_url(QString::fromLatin1(AutoUpdater::kDefaultReleaseApiUrl));
    QVERIFY(default_url.isValid());
    QCOMPARE(default_url.scheme(), QStringLiteral("https"));
    QCOMPARE(
        default_url.toString(),
        QStringLiteral("https://api.github.com/repos/ricardoquesada/vchar64/releases/latest"));
    QVERIFY(AutoUpdater::isStrictHttpsUrl(default_url));

    AutoUpdater updater;
    QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
    QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
    QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);

    const std::array<QUrl, 3> rejected_urls {
        QUrl(QStringLiteral("http://127.0.0.1:9/releases/latest")),
        QUrl(QStringLiteral("file:///etc/passwd")),
        QUrl(QStringLiteral("ftp://example.com/releases/latest")),
    };

    int expected_failures = 0;
    for (const QUrl& bad_url : rejected_urls) {
        QVERIFY(!AutoUpdater::isStrictHttpsUrl(bad_url));
        updater.checkUpdate(bad_url);
        ++expected_failures;
        QCOMPARE(failed_spy.count(), expected_failures);
        QCOMPARE(available_spy.count(), 0);
        QCOMPARE(up_to_date_spy.count(), 0);
    }

    // Verify heap-allocated singleton lifecycle and explicit teardown.
    AutoUpdater& singleton = AutoUpdater::getInstance();
    QCOMPARE(&AutoUpdater::getInstance(), &singleton);
    AutoUpdater::deleteInstance();
    AutoUpdater& recreated = AutoUpdater::getInstance();
    QCOMPARE(&AutoUpdater::getInstance(), &recreated);
    AutoUpdater::deleteInstance();
}

void TestClipboardAndNetwork::testAutoUpdaterGitHubReleaseJsonSanitizationAndSignals()
{
    AutoUpdater updater;
    updater.setCurrentVersion(QStringLiteral("1.0.0"));

    // (A) Newer GitHub release v1.2.0 with Markdown + embedded HTML/<script> release notes.
    {
        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);

        const QByteArray payload_a = QByteArrayLiteral(
            "{\n"
            "  \"tag_name\": \"v1.2.0\",\n"
            "  \"name\": \"VChar64 v1.2.0\",\n"
            "  \"published_at\": \"2026-12-15T18:30:00Z\",\n"
            "  \"draft\": false,\n"
            "  \"prerelease\": false,\n"
            "  \"html_url\": \"https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0\",\n"
            "  \"body\": \"## Highlights\\r\\n* **[NEW]** Fast `Atlas` ([docs](https://example.com))\\r\\n<ul><li>[FIX] CTM5 <b>bounds</b></li></ul><script>evil()</script>\"\n"
            "}\n");

        updater.processReleasePayload(payload_a);

        QCOMPARE(available_spy.count(), 1);
        QCOMPARE(up_to_date_spy.count(), 0);
        QCOMPARE(failed_spy.count(), 0);

        const UpdateInfo info = available_spy.at(0).at(0).value<UpdateInfo>();
        QCOMPARE(info.version, QStringLiteral("1.2.0"));
        QCOMPARE(info.releaseName, QStringLiteral("VChar64 v1.2.0"));
        QCOMPARE(info.publishedAt, QStringLiteral("2026-12-15T18:30:00Z"));
        QCOMPARE(
            info.httpsDownloadUrl,
            QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0")));
        QCOMPARE(
            info.plainTextChanges,
            QStringLiteral("Highlights\n- [NEW] Fast Atlas (docs)\n- [FIX] CTM5 bounds"));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<ul>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<li>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<b>"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("<script"), Qt::CaseInsensitive));
        QVERIFY(!info.plainTextChanges.contains(QStringLiteral("evil"), Qt::CaseInsensitive));
    }

    // (B) Equal (v1.0.0), older (0.9.5), draft, prerelease, and SemVer prerelease tags emit upToDate().
    const std::array<QByteArray, 5> up_to_date_payloads {
        QByteArrayLiteral("{\"tag_name\":\"v1.0.0\",\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v1.0.0\",\"body\":\"\"}"),
        QByteArrayLiteral("{\"tag_name\":\"0.9.5\",\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v0.9.5\",\"body\":\"\"}"),
        QByteArrayLiteral("{\"tag_name\":\"v2.0.0\",\"draft\":true,\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v2.0.0\",\"body\":\"\"}"),
        QByteArrayLiteral("{\"tag_name\":\"v2.0.0\",\"prerelease\":true,\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v2.0.0\",\"body\":\"\"}"),
        QByteArrayLiteral("{\"tag_name\":\"v2.0.0-beta.1\",\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v2.0.0-beta.1\",\"body\":\"\"}"),
    };
    for (const QByteArray& payload : up_to_date_payloads) {
        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);

        updater.processReleasePayload(payload);

        QCOMPARE(up_to_date_spy.count(), 1);
        QCOMPARE(available_spy.count(), 0);
        QCOMPARE(failed_spy.count(), 0);
    }

    // (C) Unsafe html_url schemes/paths are strictly rejected (never emitting updateAvailable).
    const std::array<QByteArray, 4> unsafe_urls {
        QByteArrayLiteral("http://evil.com/v.exe"),
        QByteArrayLiteral("file:///Applications/Calculator.app"),
        QByteArrayLiteral("javascript:alert(1)"),
        QByteArrayLiteral("/tmp/local_binary"),
    };

    for (const QByteArray& unsafe_url : unsafe_urls) {
        QVERIFY(!AutoUpdater::isStrictHttpsUrl(QUrl(QString::fromUtf8(unsafe_url), QUrl::StrictMode)));

        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);

        const QByteArray payload_c = QByteArrayLiteral("{\"tag_name\":\"v1.2.0\",\"html_url\":\"")
            + unsafe_url
            + QByteArrayLiteral("\",\"body\":\"Update\"}");
        updater.processReleasePayload(payload_c);

        QCOMPARE(available_spy.count(), 0);
        QCOMPARE(up_to_date_spy.count(), 0);
        QCOMPARE(failed_spy.count(), 1);
    }

    // (D) Malformed JSON and missing/invalid tag_name emit checkFailed.
    const std::array<QByteArray, 3> malformed_payloads {
        QByteArrayLiteral("not json at all"),
        QByteArrayLiteral("[]"),
        QByteArrayLiteral("{\"tag_name\":\"not-a-version\",\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases\"}"),
    };
    for (const QByteArray& bad_payload : malformed_payloads) {
        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);

        updater.processReleasePayload(bad_payload);

        QCOMPARE(available_spy.count(), 0);
        QCOMPARE(up_to_date_spy.count(), 0);
        QCOMPARE(failed_spy.count(), 1);
    }
}

void TestClipboardAndNetwork::testAutoUpdaterLazyBackgroundWorkerThreadAndSafeTeardown()
{
    // Obtain an unused local loopback port so the HTTPS request never leaves localhost.
    QTcpServer probe_server;
    QVERIFY(probe_server.listen(QHostAddress::LocalHost, 0));
    const quint16 closed_port = probe_server.serverPort();
    probe_server.close();

    const QUrl local_https_url(
        QStringLiteral("https://127.0.0.1:%1/repos/ricardoquesada/vchar64/releases/latest")
            .arg(closed_port));

    // (1) Construction and rejected non-HTTPS URLs must NOT spawn a background thread.
    AutoUpdater updater;
    QCOMPARE(updater.workerThread(), nullptr);
    QVERIFY(!updater.isInProgress());

    updater.checkUpdate(QUrl(QStringLiteral("http://127.0.0.1/latest")));
    QCOMPARE(updater.workerThread(), nullptr);
    QVERIFY(!updater.isInProgress());

    // (2) Valid HTTPS check lazily starts a dedicated worker thread off the GUI thread
    //     and returns immediately without blocking.
    QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
    QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);

    QElapsedTimer call_timer;
    call_timer.start();
    updater.checkUpdate(local_https_url);
    const qint64 dispatch_ms = call_timer.elapsed();

    QVERIFY(updater.isInProgress());
    QVERIFY(updater.workerThread() != nullptr);
    QVERIFY(updater.workerThread() != QThread::currentThread());
    QVERIFY2(dispatch_ms < 500, "AutoUpdater::checkUpdate() blocked the calling thread");

    // (3) Async failure from refused loopback port completes cleanly on the main thread.
    QVERIFY(finished_spy.wait(5000));
    QCOMPARE(failed_spy.count(), 1);
    QCOMPARE(finished_spy.count(), 1);
    QVERIFY(!updater.isInProgress());

    // (4) Mid-flight destruction cleanly aborts and joins the worker thread.
    {
        AutoUpdater ephemeral;
        ephemeral.checkUpdate(local_https_url);
        QVERIFY(ephemeral.workerThread() != nullptr);
        QVERIFY(ephemeral.workerThread() != QThread::currentThread());
    }
}

void TestClipboardAndNetwork::testClipboardCodecEcmBankMirroring()
{
    State ecm_state;
    ecm_state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
    QVERIFY(ecm_state.setTilePropertiesDirect(State::TileProperties { QSize(1, 1), 1 }));

    // Seed physical glyphs 0..63 with distinct patterns while keeping bytes 512..2047 zeroed.
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    for (int glyph = 0; glyph < State::ECM_CHAR_COUNT; ++glyph) {
        std::fill_n(charset.data() + static_cast<size_t>(glyph) * 8U, 8U, static_cast<uint8_t>(glyph + 1));
    }
    std::fill_n(charset.data() + 1U * 8U, 8U, uint8_t { 0x11U });
    std::fill_n(charset.data() + 5U * 8U, 8U, uint8_t { 0x55U });
    std::fill_n(charset.data() + 63U * 8U, 8U, uint8_t { 0x3FU });
    ecm_state.setCharsetBytes(charset.data(), charset.size());
    ecm_state.setTileColorDirect(69, 14U);
    ecm_state.setTileColorDirect(193, 10U);

    // 1. CHARS selection from bank 1 (offset 69 -> physical glyph 5).
    {
        State::CopyRange char_range { };
        char_range.type = State::CopyRange::CHARS;
        char_range.offset = 69;
        char_range.blockSize = 1;
        char_range.skip = 0;
        char_range.count = 1;
        char_range.sourceRowWidth = 16;
        char_range.tileProperties = ecm_state.tileProperties();

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecm_state, char_range);
        const QByteArray wire = ClipboardCodec::serialize(encoded);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
        const ClipboardPayload& decoded = decoded_result.value();

        // All 256 slots must mirror physical glyphs 0..63 across all 4 banks.
        for (int char_index = 0; char_index < 256; ++char_index) {
            const int physical_char = char_index & 0x3F;
            for (size_t row = 0; row < 8U; ++row) {
                QCOMPARE(
                    decoded.charset[static_cast<size_t>(char_index) * 8U + row],
                    ecm_state.charset()[static_cast<size_t>(physical_char) * 8U + row]);
            }
        }
        for (int bank_slot : { 5, 69, 133, 197 }) {
            QCOMPARE(decoded.charset[static_cast<size_t>(bank_slot) * 8U], uint8_t { 0x55U });
        }

        // Paste into Hi-Res at char 69 -> copies valid glyph 5 bytes (0x55) instead of zeros.
        State hires_target;
        hires_target.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        hires_target.paste(69, decoded);
        for (size_t row = 0; row < 8U; ++row) {
            QCOMPARE(hires_target.charset()[69U * 8U + row], uint8_t { 0x55U });
        }
        QCOMPARE(hires_target.tileColors()[69], uint8_t { 14U });

        // Paste into ECM at char 133 -> writes physical glyph 5 (133 & 0x3F) cleanly.
        State ecm_target;
        ecm_target.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        ecm_target.paste(133, decoded);
        for (size_t row = 0; row < 8U; ++row) {
            QCOMPARE(ecm_target.charset()[5U * 8U + row], uint8_t { 0x55U });
            QCOMPARE(ecm_target.charset()[133U * 8U + row], uint8_t { 0x00U });
        }
        QCOMPARE(ecm_target.tileColors()[133], uint8_t { 14U });
    }

    // 2. TILES selection from bank 3 (tile 193 -> physical glyph 1).
    {
        State::CopyRange tile_range { };
        tile_range.type = State::CopyRange::TILES;
        tile_range.offset = 193;
        tile_range.blockSize = 1;
        tile_range.skip = 0;
        tile_range.count = 1;
        tile_range.sourceRowWidth = 16;
        tile_range.tileProperties = ecm_state.tileProperties();

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecm_state, tile_range);
        for (int bank_slot : { 1, 65, 129, 193 }) {
            QCOMPARE(encoded.charset[static_cast<size_t>(bank_slot) * 8U], uint8_t { 0x11U });
        }
    }

    // 3. MAP selection preserves bank bits (7..6) intact.
    {
        State::MapBuffer map_cells(40U * 25U, 0x20U);
        map_cells[0] = 0x41U; // bank 1, glyph 1
        map_cells[1] = 0x85U; // bank 2, glyph 5
        map_cells[2] = 0xFFU; // bank 3, glyph 63
        QVERIFY(ecm_state.replaceMap(QSize(40, 25), map_cells));

        State::CopyRange map_range { };
        map_range.type = State::CopyRange::MAP;
        map_range.offset = 0;
        map_range.blockSize = 3;
        map_range.skip = 37;
        map_range.count = 1;
        map_range.sourceRowWidth = 40;

        const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(ecm_state, map_range);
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

    State::CopyRange selection { };
    selection.type = State::CopyRange::MAP;
    selection.offset = 1 * 10 + 2; // (2, 1) on Map 0
    selection.blockSize = 3;
    selection.skip = 7;
    selection.count = 2;
    selection.sourceRowWidth = 10;

    const ClipboardPayload encoded = ClipboardCodec::fromStateSelection(state, selection);
    const QByteArray wire = ClipboardCodec::serialize(encoded);
    const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
    QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
    const ClipboardPayload& decoded = decoded_result.value();

    // Switch to Map 1 and paste at (4, 2) -> offset 24.
    state.setMapIndex(1);
    state.paste(4 + 2 * 10, decoded);

    // Map 0 untouched; Map 1 updated only in (4..6, 2..3).
    QCOMPARE(state.mapAt(0), map0);
    for (int y = 0; y < 6; ++y) {
        for (int x = 0; x < 10; ++x) {
            const uint16_t actual = state.mapAt(1)[static_cast<size_t>(y * 10 + x)];
            if (x >= 4 && x <= 6 && y >= 2 && y <= 3) {
                const int src_x = (x - 4) + 2;
                const int src_y = (y - 2) + 1;
                QCOMPARE(actual, map0[static_cast<size_t>(src_y * 10 + src_x)]);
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
        ClipboardPayload tiles_payload;
        tiles_payload.type = State::CopyRange::TILES;
        tiles_payload.offset = 0;
        tiles_payload.blockSize = 300;
        tiles_payload.skip = 0;
        tiles_payload.count = 1;
        tiles_payload.sourceRowWidth = 300;
        tiles_payload.tileProperties = State::TileProperties {
            QSize(2, 2),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            300
        };
        for (size_t i = 0U; i < tiles_payload.charset.size(); ++i) {
            tiles_payload.charset[i] = static_cast<uint8_t>((i * 13U + 5U) & 0xFFU);
        }
        tiles_payload.tileColors = State::makeDefaultTileColorsBuffer();
        for (size_t tile_index = 0U; tile_index < 300U; ++tile_index) {
            tiles_payload.tileColors[tile_index] = static_cast<uint8_t>((tile_index * 7U + 1U) & 0x0FU);
        }
        tiles_payload.tileTable.resize(300U * 4U);
        for (size_t i = 0U; i < tiles_payload.tileTable.size(); ++i) {
            tiles_payload.tileTable[i] = static_cast<uint8_t>((i * 3U + 2U) & 0xFFU);
        }

        const QByteArray wire = ClipboardCodec::serialize(tiles_payload);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
        const ClipboardPayload& decoded = decoded_result.value();
        QCOMPARE(decoded.type, State::CopyRange::TILES);
        QCOMPARE(decoded.tileProperties, tiles_payload.tileProperties);
        QCOMPARE(decoded.tileProperties.tileCount, 300);
        QCOMPARE(decoded.tileTable, tiles_payload.tileTable);
        QCOMPARE(decoded.tileColors, tiles_payload.tileColors);
        QCOMPARE(decoded.charset, tiles_payload.charset);
    }

    // 2. v4 MAP (16-bit 300..1023 + PER_CHAR colors) & non-tile Arbitrary selection safety.
    {
        State state(QString(), QSize(4, 3));
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 1024 }));
        State::MapBuffer map_tiles = {
            299U, 300U, 450U, 0U,
            500U, 1023U, 1U, 2U,
            3U, 4U, 5U, 6U
        };
        State::ColorMapBuffer map_colors = {
            1U, 2U, 14U, 15U,
            7U, 9U, 3U, 4U,
            5U, 6U, 8U, 10U
        };
        QVERIFY(state.replaceMap(QSize(4, 3), map_tiles, map_colors));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

        State::CopyRange map_selection { };
        map_selection.type = State::CopyRange::MAP;
        map_selection.offset = 0;
        map_selection.blockSize = 3;
        map_selection.skip = 1;
        map_selection.count = 2;
        map_selection.sourceRowWidth = 4;

        const ClipboardPayload map_payload = ClipboardCodec::fromStateSelection(state, map_selection);
        QCOMPARE(map_payload.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(map_payload.tileProperties.tileCount, 0);

        const QByteArray map_wire = ClipboardCodec::serialize(map_payload);
        const vchar64::Result<ClipboardPayload> decoded_map_result = ClipboardCodec::deserialize(map_wire);
        QVERIFY2(decoded_map_result.isOk(), qPrintable(decoded_map_result.errorMessage()));
        const ClipboardPayload& decoded_map = decoded_map_result.value();
        QCOMPARE(decoded_map.mapCells, (State::MapBuffer { 299U, 300U, 450U, 500U, 1023U, 1U }));
        QCOMPARE(decoded_map.mapColors, (State::ColorMapBuffer { 1U, 2U, 14U, 7U, 9U, 3U }));

        // Also confirm CHARS selection from Arbitrary state normalizes layoutMode=0, tileCount=0.
        State::CopyRange char_selection { };
        char_selection.type = State::CopyRange::CHARS;
        char_selection.offset = 0;
        char_selection.blockSize = 4;
        char_selection.skip = 28;
        char_selection.count = 2;
        char_selection.sourceRowWidth = 32;
        const ClipboardPayload chars_payload = ClipboardCodec::fromStateSelection(state, char_selection);
        QCOMPARE(chars_payload.tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA);
        QCOMPARE(chars_payload.tileProperties.tileCount, 0);
        const vchar64::Result<ClipboardPayload> decoded_chars_result = ClipboardCodec::deserialize(ClipboardCodec::serialize(chars_payload));
        QVERIFY2(decoded_chars_result.isOk(), qPrintable(decoded_chars_result.errorMessage()));
    }

    // 3. v4 adversarial rejections.
    {
        // Truncated below 60-byte header.
        QByteArray short_v4 = BuildRawClipEnvelopeV4(
            kClipMagic, 4U, 0, 0, 1, 0, 1, 32, 1, 1, 1, 0U, 0U, QByteArray { });
        QCOMPARE(short_v4.size(), static_cast<qsizetype>(56));
        QVERIFY(!ClipboardCodec::deserialize(short_v4).isOk());

        // Odd byte_count on v4 MAP.
        QByteArray odd_map_body;
        QDataStream odd_map_stream(&odd_map_body, QIODevice::WriteOnly);
        odd_map_stream.setByteOrder(QDataStream::LittleEndian);
        odd_map_stream.setVersion(QDataStream::Qt_6_0);
        odd_map_stream << static_cast<quint32>(3U);
        odd_map_body.append(QByteArray(3, '\x01'));
        odd_map_stream << static_cast<quint32>(0U);
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 2, 0, 1, 0, 1, 1, 1, 1, 1, 0U, 0U, odd_map_body))
                .isOk());

        // layoutMode > TILE_LAYOUT_FORMULA_SHEET (3U) with matching body size must fail with HeaderOutOfBounds.
        QByteArray tiles_body;
        QDataStream tiles_stream(&tiles_body, QIODevice::WriteOnly);
        tiles_stream.setByteOrder(QDataStream::LittleEndian);
        tiles_stream.setVersion(QDataStream::Qt_6_0);
        tiles_stream << static_cast<quint32>(State::CHAR_BUFFER_SIZE + 256);
        tiles_body.append(QByteArray(State::CHAR_BUFFER_SIZE + 256, '\x00'));
        const vchar64::Result<ClipboardPayload> bad_layout_mode = ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 3U, 256U, tiles_body));
        QVERIFY(!bad_layout_mode.isOk());
        QCOMPARE(bad_layout_mode.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QVERIFY2(
            bad_layout_mode.errorMessage().contains(QStringLiteral("layoutMode")),
            qPrintable(bad_layout_mode.errorMessage()));

        // TILE_LAYOUT_ARBITRARY (1U) with interleaved != 1 must fail with HeaderOutOfBounds.
        QByteArray one_arb_body;
        QDataStream one_arb_stream(&one_arb_body, QIODevice::WriteOnly);
        one_arb_stream.setByteOrder(QDataStream::LittleEndian);
        one_arb_stream.setVersion(QDataStream::Qt_6_0);
        one_arb_stream << static_cast<quint32>(State::CHAR_BUFFER_SIZE + 1 + 4);
        one_arb_body.append(QByteArray(State::CHAR_BUFFER_SIZE + 1 + 4, '\x00'));
        const vchar64::Result<ClipboardPayload> bad_arb_interleaved = ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 2, 2, 2, 1U, 1U, one_arb_body));
        QVERIFY(!bad_arb_interleaved.isOk());
        QCOMPARE(bad_arb_interleaved.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QVERIFY2(
            bad_arb_interleaved.errorMessage().contains(QStringLiteral("interleaved")),
            qPrintable(bad_arb_interleaved.errorMessage()));

        // TILE_LAYOUT_FORMULA_SHEET (2U) with interleaved < tileWidth must fail with HeaderOutOfBounds.
        const vchar64::Result<ClipboardPayload> bad_sheet_stride = ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 2, 2, 1, 2U, 256U, tiles_body));
        QVERIFY(!bad_sheet_stride.isOk());
        QCOMPARE(bad_sheet_stride.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QVERIFY2(
            bad_sheet_stride.errorMessage().contains(QStringLiteral("row stride")),
            qPrintable(bad_sheet_stride.errorMessage()));

        // Valid TILE_LAYOUT_FORMULA_SHEET (2x2, interleaved = 16) round-trips cleanly.
        {
            ClipboardPayload sheet_payload;
            sheet_payload.type = State::CopyRange::TILES;
            sheet_payload.offset = 0;
            sheet_payload.blockSize = 1;
            sheet_payload.skip = 0;
            sheet_payload.count = 1;
            sheet_payload.sourceRowWidth = 1;
            sheet_payload.tileProperties = State::TileProperties {
                QSize(2, 2),
                16,
                State::TILE_LAYOUT_FORMULA_SHEET,
                0
            };
            sheet_payload.tileColors = State::makeDefaultTileColorsBuffer();
            const QByteArray sheet_wire = ClipboardCodec::serialize(sheet_payload);
            const vchar64::Result<ClipboardPayload> sheet_decoded = ClipboardCodec::deserialize(sheet_wire);
            QVERIFY2(sheet_decoded.isOk(), qPrintable(sheet_decoded.errorMessage()));
            QCOMPARE(sheet_decoded.value().tileProperties.layoutMode, State::TILE_LAYOUT_FORMULA_SHEET);
            QCOMPARE(sheet_decoded.value().tileProperties.interleaved, 16);
        }

        // Arbitrary TILES with tileCount == 0 or tileCount == 1,025.
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1U, 0U, tiles_body))
                .isOk());
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1U, 1025U, tiles_body))
                .isOk());

        // Truncated tileTable (Arbitrary 2x2, tileCount=2 requires 2048 + 2 + 8 = 2058, give 2050).
        QByteArray truncated_table_body;
        QDataStream truncated_table_stream(&truncated_table_body, QIODevice::WriteOnly);
        truncated_table_stream.setByteOrder(QDataStream::LittleEndian);
        truncated_table_stream.setVersion(QDataStream::Qt_6_0);
        truncated_table_stream << static_cast<quint32>(State::CHAR_BUFFER_SIZE + 2 + 8);
        truncated_table_body.append(QByteArray(State::CHAR_BUFFER_SIZE + 2, '\x00'));
        QVERIFY(!ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 0, 1, 1, 2, 2, 1, 1U, 2U, truncated_table_body))
                .isOk());

        // Multi-row TILES overrun (count=2, skip=15, tileCount=4 -> span exceeds tileCount).
        QByteArray four_tile_body;
        QDataStream four_tile_stream(&four_tile_body, QIODevice::WriteOnly);
        four_tile_stream.setByteOrder(QDataStream::LittleEndian);
        four_tile_stream.setVersion(QDataStream::Qt_6_0);
        const quint32 four_tile_bytes = static_cast<quint32>(State::CHAR_BUFFER_SIZE + 4 + 4 * 2 * 2);
        four_tile_stream << four_tile_bytes;
        four_tile_body.append(QByteArray(static_cast<int>(four_tile_bytes), '\x00'));
        const vchar64::Result<ClipboardPayload> multi_row_overrun = ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(kClipMagic, 4U, 1, 0, 1, 15, 2, 16, 2, 2, 1, 1U, 4U, four_tile_body));
        QVERIFY(!multi_row_overrun.isOk());
        QCOMPARE(multi_row_overrun.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

        // Abusive single-row skip (> State::kMaxArbitraryTiles).
        const vchar64::Result<ClipboardPayload> abusive_skip = ClipboardCodec::deserialize(
            BuildRawClipEnvelopeV4(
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
                four_tile_body));
        QVERIFY(!abusive_skip.isOk());
        QCOMPARE(abusive_skip.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 4. TilesetWidget-style single-row TILES copy/paste when tileCount < _tileColumns
    //    (e.g., 4 2x2 tiles -> _tileColumns=16, offset=0, blockSize=1, count=1, skip=15).
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        state.resetCharsetBuffer();
        State::CharsetBuffer seeded_charset = State::makeDefaultCharsetBuffer();
        seeded_charset[10U * 8U] = 0xAAU;
        seeded_charset[11U * 8U] = 0xBBU;
        seeded_charset[12U * 8U] = 0xCCU;
        seeded_charset[13U * 8U] = 0xDDU;
        state.setCharsetBytes(seeded_charset.data(), seeded_charset.size());
        state.setTileCharIndex(0, 0, 0, 10, false);
        state.setTileCharIndex(0, 1, 0, 11, false);
        state.setTileCharIndex(0, 0, 1, 12, false);
        state.setTileCharIndex(0, 1, 1, 13, false);
        state.setTileColorDirect(0, 7U);
        state.clearUndoStack();

        State::CopyRange selection { };
        selection.type = State::CopyRange::TILES;
        selection.offset = 0;
        selection.blockSize = 1;
        selection.skip = 15;
        selection.count = 1;
        selection.sourceRowWidth = 16;
        selection.tileProperties = state.getTileProperties();

        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(state, selection);
        const QByteArray wire = ClipboardCodec::serialize(payload);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));

        const ClipboardPayload& decoded = decoded_result.value();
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

        ClipboardPayload tile_payload { };
        tile_payload.type = State::CopyRange::TILES;
        tile_payload.offset = 0;
        tile_payload.blockSize = 1;
        tile_payload.skip = 0;
        tile_payload.count = 1;
        tile_payload.sourceRowWidth = 1;
        tile_payload.tileProperties = State::TileProperties { QSize(3, 3), 1 };
        tile_payload.charset = State::makeDefaultCharsetBuffer();
        tile_payload.charset[0 * 8] = 0xAAU; // src tile 0 char 0
        tile_payload.charset[8 * 8] = 0x55U; // src tile 0 char 8
        tile_payload.tileColors = State::makeDefaultTileColorsBuffer();
        tile_payload.tileColors[0] = 0x0DU;

        state.paste(7, tile_payload);
        QCOMPARE(state.charset()[63U * 8U], static_cast<uint8_t>(0xAAU));
        QCOMPARE(state.charset()[71U * 8U], static_cast<uint8_t>(0x55U));
        QCOMPARE(state.tileColors()[7], static_cast<uint8_t>(0x0DU));
    }

    // 2. Arbitrary -> Arbitrary paste(tileIndex, ClipboardPayload) at tile 290.
    {
        State source_state;
        QVERIFY(source_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        source_state.resetCharsetBuffer();
        source_state.setTileCharIndex(5, 0, 0, 10, false);
        source_state.setTileCharIndex(5, 1, 0, 11, false);
        source_state.setTileCharIndex(5, 0, 1, 10, false);
        source_state.setTileCharIndex(5, 1, 1, 12, false);
        source_state.setTileColorDirect(5, 14U);

        State::CharsetBuffer source_charset = State::makeDefaultCharsetBuffer();
        source_charset[10U * 8U] = 0xA1U;
        source_charset[11U * 8U] = 0xB2U;
        source_charset[12U * 8U] = 0xC3U;
        source_charset[99U * 8U] = 0xFFU;
        source_state.setCharsetBytes(source_charset.data(), source_charset.size());

        State::CopyRange selection { };
        selection.type = State::CopyRange::TILES;
        selection.offset = 5;
        selection.blockSize = 1;
        selection.skip = 0;
        selection.count = 1;
        selection.sourceRowWidth = 1;
        selection.tileProperties = source_state.getTileProperties();
        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(source_state, selection);

        State target_state;
        QVERIFY(target_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        State::CharsetBuffer target_seed(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0x55U });
        target_state.setCharsetBytes(target_seed.data(), target_seed.size());
        target_state.setTileCharIndex(290, 0, 0, 1, false);
        target_state.setTileColorDirect(290, 3U);
        target_state.clearUndoStack();

        const std::vector<uint16_t> before_table = target_state.tileTable();
        const State::TileColorsBuffer before_colors = target_state.tileColors();
        const State::CharsetBuffer before_charset = target_state.charset();

        target_state.paste(290, payload);
        QCOMPARE(target_state.getTileCharIndex(290, 0, 0), 10);
        QCOMPARE(target_state.getTileCharIndex(290, 1, 0), 11);
        QCOMPARE(target_state.getTileCharIndex(290, 0, 1), 10);
        QCOMPARE(target_state.getTileCharIndex(290, 1, 1), 12);
        QCOMPARE(target_state.tileColors()[290], static_cast<uint8_t>(14U));
        QCOMPARE(target_state.charset()[10U * 8U], static_cast<uint8_t>(0xA1U));
        QCOMPARE(target_state.charset()[11U * 8U], static_cast<uint8_t>(0xB2U));
        QCOMPARE(target_state.charset()[12U * 8U], static_cast<uint8_t>(0xC3U));
        QCOMPARE(target_state.charset()[99U * 8U], static_cast<uint8_t>(0x55U));

        target_state.undo();
        QCOMPARE(target_state.tileTable(), before_table);
        QCOMPARE(target_state.tileColors(), before_colors);
        QCOMPARE(target_state.charset(), before_charset);

        target_state.redo();
        QCOMPARE(target_state.getTileCharIndex(290, 0, 0), 10);
        QCOMPARE(target_state.getTileCharIndex(290, 1, 1), 12);
        QCOMPARE(target_state.tileColors()[290], static_cast<uint8_t>(14U));
    }

    // 3. Cross-mode paste: Formulaic -> Arbitrary and Arbitrary -> Formulaic.
    {
        State formula_source;
        QVERIFY(formula_source.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        State::CharsetBuffer formula_charset = State::makeDefaultCharsetBuffer();
        formula_charset[4U * 8U] = 0x11U;
        formula_charset[5U * 8U] = 0x22U;
        formula_charset[6U * 8U] = 0x33U;
        formula_charset[7U * 8U] = 0x44U;
        formula_source.setCharsetBytes(formula_charset.data(), formula_charset.size());
        formula_source.setTileColorDirect(1, 6U);

        State::CopyRange formula_selection { };
        formula_selection.type = State::CopyRange::TILES;
        formula_selection.offset = 1;
        formula_selection.blockSize = 1;
        formula_selection.count = 1;
        formula_selection.sourceRowWidth = 1;
        formula_selection.tileProperties = formula_source.getTileProperties();
        const ClipboardPayload formula_payload = ClipboardCodec::fromStateSelection(formula_source, formula_selection);

        State arbitrary_target;
        QVERIFY(arbitrary_target.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        const int before_target_char0 = arbitrary_target.getTileCharIndex(2, 0, 0);
        arbitrary_target.clearUndoStack();
        arbitrary_target.paste(2, formula_payload);
        QCOMPARE(arbitrary_target.getTileCharIndex(2, 0, 0), 4);
        QCOMPARE(arbitrary_target.getTileCharIndex(2, 1, 1), 7);
        QCOMPARE(arbitrary_target.charset()[4U * 8U], static_cast<uint8_t>(0x11U));
        QCOMPARE(arbitrary_target.tileColors()[2], static_cast<uint8_t>(6U));
        arbitrary_target.undo();
        QCOMPARE(arbitrary_target.getTileCharIndex(2, 0, 0), before_target_char0);

        // Arbitrary -> Formulaic.
        State arbitrary_source;
        QVERIFY(arbitrary_source.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 }));
        arbitrary_source.setTileCharIndex(0, 0, 0, 20, false);
        arbitrary_source.setTileCharIndex(0, 1, 0, 21, false);
        arbitrary_source.setTileCharIndex(0, 0, 1, 22, false);
        arbitrary_source.setTileCharIndex(0, 1, 1, 23, false);
        arbitrary_source.setTileColorDirect(0, 9U);
        State::CharsetBuffer arbitrary_charset = State::makeDefaultCharsetBuffer();
        arbitrary_charset[20U * 8U] = 0x99U;
        arbitrary_charset[23U * 8U] = 0x77U;
        arbitrary_source.setCharsetBytes(arbitrary_charset.data(), arbitrary_charset.size());
        State::CopyRange arbitrary_selection { };
        arbitrary_selection.type = State::CopyRange::TILES;
        arbitrary_selection.offset = 0;
        arbitrary_selection.blockSize = 1;
        arbitrary_selection.count = 1;
        arbitrary_selection.sourceRowWidth = 1;
        arbitrary_selection.tileProperties = arbitrary_source.getTileProperties();
        const ClipboardPayload arbitrary_payload = ClipboardCodec::fromStateSelection(arbitrary_source, arbitrary_selection);

        State formula_target;
        QVERIFY(formula_target.setTilePropertiesDirect({ QSize(2, 2), 1 }));
        formula_target.clearUndoStack();
        formula_target.paste(3, arbitrary_payload);
        QCOMPARE(formula_target.charset()[12U * 8U], static_cast<uint8_t>(0x99U));
        QCOMPARE(formula_target.charset()[15U * 8U], static_cast<uint8_t>(0x77U));
        QCOMPARE(formula_target.tileColors()[3], static_cast<uint8_t>(9U));
        formula_target.undo();
        QCOMPARE(formula_target.charset()[12U * 8U], static_cast<uint8_t>(0U));
    }

    // 4. Multi-row (2x2 rectangle, blockSize=2, count=2, skip=14) Arbitrary TILES paste with partial boundary clipping.
    {
        State source_state;
        QVERIFY(source_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        source_state.resetCharsetBuffer();

        State::CharsetBuffer source_charset = State::makeDefaultCharsetBuffer();
        for (uint8_t glyph = 1U; glyph <= 16U; ++glyph) {
            source_charset[static_cast<size_t>(glyph) * 8U] = static_cast<uint8_t>(0xA0U + glyph);
        }
        source_state.setCharsetBytes(source_charset.data(), source_charset.size());

        static constexpr std::array<int, 4> kCopiedTiles = { 0, 1, 16, 17 };
        for (size_t i = 0U; i < kCopiedTiles.size(); ++i) {
            const int tile = kCopiedTiles[i];
            const int base_char = static_cast<int>(i) * 4 + 1;
            source_state.setTileCharIndex(tile, 0, 0, base_char, false);
            source_state.setTileCharIndex(tile, 1, 0, base_char + 1, false);
            source_state.setTileCharIndex(tile, 0, 1, base_char + 2, false);
            source_state.setTileCharIndex(tile, 1, 1, base_char + 3, false);
            source_state.setTileColorDirect(tile, static_cast<uint8_t>(i + 2U));
        }

        State::CopyRange selection { };
        selection.type = State::CopyRange::TILES;
        selection.offset = 0;
        selection.blockSize = 2;
        selection.skip = 14;
        selection.count = 2;
        selection.sourceRowWidth = 16;
        selection.tileProperties = source_state.getTileProperties();

        const ClipboardPayload payload = ClipboardCodec::fromStateSelection(source_state, selection);
        const QByteArray wire = ClipboardCodec::serialize(payload);
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
        QVERIFY2(decoded_result.isOk(), qPrintable(decoded_result.errorMessage()));
        const ClipboardPayload& decoded = decoded_result.value();

        // Paste at tile 3 in a 20-tile Arbitrary document:
        // Row 0 -> dst tiles 3, 4 (from src 0, 1).
        // Row 1 (+16 stride) -> dst tile 19 (from src 16); dst tile 20 (src 17) is clipped.
        State target_state;
        QVERIFY(target_state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 20 }));
        State::CharsetBuffer target_seed(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0x55U });
        target_state.setCharsetBytes(target_seed.data(), target_seed.size());
        for (int tile_index = 0; tile_index < 20; ++tile_index) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    target_state.setTileCharIndex(tile_index, x, y, 200 + tile_index, false);
                }
            }
            target_state.setTileColorDirect(tile_index, 1U);
        }
        target_state.clearUndoStack();

        const std::vector<uint16_t> before_table = target_state.tileTable();
        const State::TileColorsBuffer before_colors = target_state.tileColors();
        const State::CharsetBuffer before_charset = target_state.charset();

        target_state.paste(3, decoded);

        // Row 0 landed on tiles 3 and 4.
        QCOMPARE(target_state.getTileCharIndex(3, 0, 0), 1);
        QCOMPARE(target_state.getTileCharIndex(3, 1, 1), 4);
        QCOMPARE(target_state.tileColors()[3], static_cast<uint8_t>(2U));
        QCOMPARE(target_state.getTileCharIndex(4, 0, 0), 5);
        QCOMPARE(target_state.getTileCharIndex(4, 1, 1), 8);
        QCOMPARE(target_state.tileColors()[4], static_cast<uint8_t>(3U));

        // Stride-skipped tiles (5..18) remain untouched.
        for (int tile_index = 5; tile_index <= 18; ++tile_index) {
            QCOMPARE(target_state.getTileCharIndex(tile_index, 0, 0), 200 + tile_index);
            QCOMPARE(target_state.tileColors()[static_cast<size_t>(tile_index)], static_cast<uint8_t>(1U));
        }

        // Row 1 landed on tile 19 (from src 16); src 17 was clipped past maxTiles().
        QCOMPARE(target_state.getTileCharIndex(19, 0, 0), 9);
        QCOMPARE(target_state.getTileCharIndex(19, 1, 1), 12);
        QCOMPARE(target_state.tileColors()[19], static_cast<uint8_t>(4U));

        // Charset glyphs for tiles 0, 1, 16 (chars 1..12) were copied; clipped tile 17 glyphs (13..16) were not.
        for (int glyph = 1; glyph <= 12; ++glyph) {
            QCOMPARE(
                target_state.charset()[static_cast<size_t>(glyph) * 8U],
                static_cast<uint8_t>(0xA0U + static_cast<unsigned int>(glyph)));
        }
        for (int glyph = 13; glyph <= 16; ++glyph) {
            QCOMPARE(target_state.charset()[static_cast<size_t>(glyph) * 8U], static_cast<uint8_t>(0x55U));
        }

        // Undo/redo restores and reapplies cleanly.
        target_state.undo();
        QCOMPARE(target_state.tileTable(), before_table);
        QCOMPARE(target_state.tileColors(), before_colors);
        QCOMPARE(target_state.charset(), before_charset);

        target_state.redo();
        QCOMPARE(target_state.getTileCharIndex(3, 0, 0), 1);
        QCOMPARE(target_state.getTileCharIndex(4, 0, 0), 5);
        QCOMPARE(target_state.getTileCharIndex(19, 0, 0), 9);
        QCOMPARE(target_state.tileColors()[19], static_cast<uint8_t>(4U));
        QCOMPARE(target_state.charset()[13U * 8U], static_cast<uint8_t>(0x55U));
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

        for (int tile_index = 0; tile_index < 300; ++tile_index) {
            state.setTileColorDirect(tile_index, static_cast<uint8_t>((tile_index % 15) + 1));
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

        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(state);
        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);

        // Rows 0..7: raw charset 0..255 in cols 0..31, 0x20 in cols 32..39.
        for (int row = 0; row < 8; ++row) {
            for (int col = 0; col < 32; ++col) {
                QCOMPARE(screen[static_cast<size_t>(row * 40 + col)], static_cast<uint8_t>(row * 32 + col));
            }
            for (int col = 32; col < 40; ++col) {
                QCOMPARE(screen[static_cast<size_t>(row * 40 + col)], uint8_t { 0x20U });
            }
        }
        // Rows 8..11: blank separator.
        for (size_t cell_index = 320U; cell_index < 480U; ++cell_index) {
            QCOMPARE(screen[cell_index], uint8_t { 0x20U });
        }

        // Tile 0 at row 12..13, cols 0..1 -> { 1, 2, 1, 2 }.
        QCOMPARE(screen[12U * 40U + 0U], uint8_t { 1U });
        QCOMPARE(screen[12U * 40U + 1U], uint8_t { 2U });
        QCOMPARE(screen[13U * 40U + 0U], uint8_t { 1U });
        QCOMPARE(screen[13U * 40U + 1U], uint8_t { 2U });
        QCOMPARE(color_ram[12U * 40U + 0U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));
        QCOMPARE(color_ram[13U * 40U + 1U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));

        // Tile 25 at row 14..15, cols 18..19 -> { 9, 9, 9, 9 }.
        QCOMPARE(screen[14U * 40U + 18U], uint8_t { 9U });
        QCOMPARE(screen[14U * 40U + 19U], uint8_t { 9U });
        QCOMPARE(screen[15U * 40U + 18U], uint8_t { 9U });
        QCOMPARE(screen[15U * 40U + 19U], uint8_t { 9U });
        QCOMPARE(color_ram[14U * 40U + 18U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));
        QCOMPARE(color_ram[15U * 40U + 19U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));

        // Tile 95 at row 22..23, cols 30..31 -> { 14, 15, 16, 17 }.
        QCOMPARE(screen[22U * 40U + 30U], uint8_t { 14U });
        QCOMPARE(screen[22U * 40U + 31U], uint8_t { 15U });
        QCOMPARE(screen[23U * 40U + 30U], uint8_t { 16U });
        QCOMPARE(screen[23U * 40U + 31U], uint8_t { 17U });
        QCOMPARE(color_ram[22U * 40U + 30U], static_cast<uint8_t>(state.tileColors()[95] & 0x0FU));

        // Charset color region rows 0..7 reflects lowest referencing tile (char 9 -> tile 25).
        QCOMPARE(color_ram[9U], static_cast<uint8_t>(state.tileColors()[25] & 0x0FU));
        QCOMPARE(color_ram[1U], static_cast<uint8_t>(state.tileColors()[0] & 0x0FU));

        // Row 24 ([960..1000)) must remain untouched by tile 96+ (all 0x20 / 0x08).
        for (size_t cell_index = 960U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(screen[cell_index], uint8_t { 0x20U });
            QCOMPARE(color_ram[cell_index], uint8_t { 0x08U });
        }
        for (size_t cell_index = 0U; cell_index < 1000U; ++cell_index) {
            QVERIFY(color_ram[cell_index] <= uint8_t { 0x0FU });
        }
    }

    // 2. 1x1 Arbitrary with 1,024 tiles (places 416 tiles across rows 12..24, cols 0..31).
    {
        State state_1x1;
        QVERIFY(state_1x1.setTilePropertiesDirect(
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
        state_1x1.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        for (int tile_index = 0; tile_index < State::kMaxArbitraryTiles; ++tile_index) {
            state_1x1.setTileCharIndex(tile_index, 0, 0, tile_index & 0xFF, false);
            state_1x1.setTileColorDirect(tile_index, static_cast<uint8_t>(tile_index & 0x0F));
        }

        const vchar64::C64ScreenBuffer screen_1x1 = vchar64::buildC64PreviewScreen(state_1x1);
        const vchar64::C64ScreenBuffer color_1x1 = vchar64::buildC64PreviewColorRam(state_1x1);

        // Tile 415 lands at row 24, col 31.
        QCOMPARE(screen_1x1[24U * 40U + 31U], static_cast<uint8_t>(415U & 0xFFU));
        QCOMPARE(color_1x1[24U * 40U + 31U], static_cast<uint8_t>(415U & 0x0FU));
        for (int row = 12; row < 25; ++row) {
            for (int col = 32; col < 40; ++col) {
                QCOMPARE(screen_1x1[static_cast<size_t>(row * 40 + col)], uint8_t { 0x20U });
                QCOMPARE(color_1x1[static_cast<size_t>(row * 40 + col)], uint8_t { 0x08U });
            }
        }
    }

    // 3. 8x8 Arbitrary with 1,024 tiles stops safely after row 12..19 (cols 0..31); [800..1000) untouched.
    {
        State state_8x8;
        QVERIFY(state_8x8.setTilePropertiesDirect(
            State::TileProperties { QSize(8, 8), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
        state_8x8.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        state_8x8.setTileCharIndex(0, 0, 0, 0x41, false);
        state_8x8.setTileCharIndex(3, 7, 7, 0x5A, false);
        state_8x8.setTileCharIndex(4, 0, 0, 0x7F, false);
        state_8x8.setTileColorDirect(3, 5U);
        state_8x8.setTileColorDirect(4, 12U);

        const vchar64::C64ScreenBuffer screen_8x8 = vchar64::buildC64PreviewScreen(state_8x8);
        const vchar64::C64ScreenBuffer color_8x8 = vchar64::buildC64PreviewColorRam(state_8x8);

        QCOMPARE(screen_8x8[12U * 40U + 0U], uint8_t { 0x41U });
        QCOMPARE(screen_8x8[19U * 40U + 31U], uint8_t { 0x5AU });
        QCOMPARE(color_8x8[19U * 40U + 31U], uint8_t { 5U });
        for (size_t cell_index = 800U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(screen_8x8[cell_index], uint8_t { 0x20U });
            QCOMPARE(color_8x8[cell_index], uint8_t { 0x08U });
        }
    }

    // 4. 1-arg TileProperties overload leaves Arbitrary tile region blank rather than synthesizing.
    {
        const vchar64::C64ScreenBuffer blank_arbitrary = vchar64::buildC64PreviewScreen(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
        for (size_t cell_index = 480U; cell_index < 1000U; ++cell_index) {
            QCOMPARE(blank_arbitrary[cell_index], uint8_t { 0x20U });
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
    QTcpSocket* const server_socket = server.nextPendingConnection();
    QVERIFY(server_socket != nullptr);

    MockContikiPreviewServer contiki(server_socket, /*auto_pong=*/true);
    QTRY_VERIFY(
        preview.isConnected()
        && !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));

    // 1. tileUpdated(0) on { 5, 5, 5, 5 } must deduplicate to a single TYPE_SET_CHAR(5) packet.
    contiki.ClearRecordedPackets();
    emit state.tileUpdated(0);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        int set_char_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++set_char_count;
                QCOMPARE(packet.address_or_index, static_cast<uint16_t>(5U));
                QCOMPARE(std::memcmp(packet.payload.constData(), state.getCharAtIndex(5), 8U), 0);
            }
        }
        QCOMPARE(set_char_count, 1);
    }

    // 2. tileUpdated(1) on { 5, 6, 7, 8 } emits 4 distinct TYPE_SET_CHAR packets.
    contiki.ClearRecordedPackets();
    emit state.tileUpdated(1);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    {
        std::set<uint16_t> sent_chars;
        int set_char_count = 0;
        for (const ParsedWirePacket& packet : contiki.packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHAR)) {
                ++set_char_count;
                sent_chars.insert(packet.address_or_index);
            }
        }
        QCOMPARE(set_char_count, 4);
        QCOMPARE(sent_chars, (std::set<uint16_t> { 5U, 6U, 7U, 8U }));
    }

    // 3. setTileCharIndex(1, 0, 0, 9, false) emits tileCompositionUpdated(1) -> updates 0xA5E0, 0xD800, 0xD9E0.
    contiki.ClearRecordedPackets();
    state.setTileCharIndex(1, 0, 0, 9, false);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD9E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    const vchar64::C64ScreenBuffer expected_screen = vchar64::buildC64PreviewScreen(state);
    const vchar64::C64ScreenBuffer expected_color_ram = vchar64::buildC64PreviewColorRam(state);
    bool saw_updated_a5e0 = false;
    bool saw_updated_d800 = false;
    bool saw_updated_d9e0 = false;
    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM) && packet.address_or_index == 0xA5E0U) {
            QCOMPARE(packet.count, static_cast<uint16_t>(520U));
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(2)), uint8_t { 9U });
            QCOMPARE(std::memcmp(packet.payload.constData(), expected_screen.data() + 480U, 520U), 0);
            saw_updated_a5e0 = true;
        } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM) && packet.address_or_index == 0xD800U) {
            QCOMPARE(packet.count, static_cast<uint16_t>(320U));
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(9)), uint8_t { 5U });
            QCOMPARE(std::memcmp(packet.payload.constData(), expected_color_ram.data(), 320U), 0);
            saw_updated_d800 = true;
        } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM) && packet.address_or_index == 0xD9E0U) {
            QCOMPARE(packet.count, static_cast<uint16_t>(520U));
            QCOMPARE(std::memcmp(packet.payload.constData(), expected_color_ram.data() + 480U, 520U), 0);
            saw_updated_d9e0 = true;
        }
    }
    QVERIFY(saw_updated_a5e0);
    QVERIFY(saw_updated_d800);
    QVERIFY(saw_updated_d9e0);

    // 4. tileAdd() emits tileCompositionUpdated(-1) -> updates 0xA5E0 with tile 4 at cols 8..9.
    contiki.ClearRecordedPackets();
    state.tileAdd();
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    const vchar64::C64ScreenBuffer expected_added_screen = vchar64::buildC64PreviewScreen(state);
    bool saw_added_tile_a5e0 = false;
    for (const ParsedWirePacket& packet : contiki.packets()) {
        if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM) && packet.address_or_index == 0xA5E0U) {
            QCOMPARE(std::memcmp(packet.payload.constData(), expected_added_screen.data() + 480U, 520U), 0);
            saw_added_tile_a5e0 = true;
        }
    }
    QVERIFY(saw_added_tile_a5e0);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecV5BitmapCharset16BitTilesAndScreenColors()
{
    QCOMPARE(ClipboardCodec::kFormatVersion, 5U);

    // 1. v5 TILES round-trip: 1,000-char Bitmap charset (8,000 B), 16-bit LE tileTable (chars >= 256),
    //    and per-tile Screen RAM colors.
    {
        ClipboardPayload tiles_payload;
        tiles_payload.type = State::CopyRange::TILES;
        tiles_payload.offset = 0;
        tiles_payload.blockSize = 300;
        tiles_payload.skip = 0;
        tiles_payload.count = 1;
        tiles_payload.sourceRowWidth = 300;
        tiles_payload.tileProperties = State::TileProperties {
            QSize(2, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            300
        };
        tiles_payload.charset = State::makeDefaultCharsetBuffer(1000);
        tiles_payload.charset[999U * 8U + 7U] = 0xC3U;
        tiles_payload.tileColors = State::makeDefaultTileColorsBuffer(300);
        tiles_payload.tileColors[299] = 0x0EU;
        tiles_payload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(300);
        tiles_payload.tileScreenColors[299] = 0x7AU;
        tiles_payload.tileTable.resize(300U * 2U, uint16_t { 0U });
        tiles_payload.tileTable[299U * 2U + 0U] = 512U;
        tiles_payload.tileTable[299U * 2U + 1U] = 999U;

        const QByteArray encoded = ClipboardCodec::serialize(tiles_payload);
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
        ClipboardPayload map_payload;
        map_payload.type = State::CopyRange::MAP;
        map_payload.offset = 0;
        map_payload.blockSize = 3;
        map_payload.skip = 0;
        map_payload.count = 2;
        map_payload.sourceRowWidth = 3;
        map_payload.mapCells = { 10U, 500U, 1500U, 2000U, 3000U, 4095U };
        map_payload.mapColors = { 1U, 2U, 3U, 13U, 14U, 15U };
        map_payload.mapScreenColors = { 0x10U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU };

        const QByteArray encoded = ClipboardCodec::serialize(map_payload);
        const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(encoded);
        QVERIFY2(decoded.isOk(), decoded.isOk() ? "" : qPrintable(decoded.error().detail));
        QCOMPARE(decoded.value().mapCells, map_payload.mapCells);
        QCOMPARE(decoded.value().mapColors, map_payload.mapColors);
        QCOMPARE(decoded.value().mapScreenColors, map_payload.mapScreenColors);

        // Truncated before screen-color trailer must fail cleanly.
        const QByteArray truncated = encoded.left(encoded.size() - 3);
        QVERIFY(!ClipboardCodec::deserialize(truncated).isOk());
    }

    // 3. v5 CHARS round-trip with >2,048 B charset + tileScreenColors.
    {
        ClipboardPayload chars_payload;
        chars_payload.type = State::CopyRange::CHARS;
        chars_payload.offset = 300;
        chars_payload.blockSize = 16;
        chars_payload.skip = 0;
        chars_payload.count = 1;
        chars_payload.sourceRowWidth = 32;
        chars_payload.charset = State::makeDefaultCharsetBuffer(512);
        chars_payload.charset[315U * 8U] = 0x99U;
        chars_payload.tileColors = State::makeDefaultTileColorsBuffer(512);
        chars_payload.tileColors[315] = 0x0BU;
        chars_payload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(512);
        chars_payload.tileScreenColors[315] = 0xE2U;

        const QByteArray encoded = ClipboardCodec::serialize(chars_payload);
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
    State::CharsetBuffer bitmap_charset = State::makeDefaultCharsetBuffer(1000);
    bitmap_charset[0] = 0xAAU;
    bitmap_charset[999U * 8U] = 0x55U;
    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(1000);
    State::TileScreenColorsBuffer screen_colors = State::makeDefaultTileScreenColorsBuffer(1000);
    const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 1000 };
    const State::MapBuffer map(40U * 25U, uint16_t { 0U });
    QVERIFY(state.assignImportedBuffers(
        bitmap_charset,
        tile_colors,
        QSize(40, 25),
        { map },
        { },
        tile_properties,
        { },
        State::CHARACTER_MODE_BITMAP_HIRES,
        screen_colors,
        { }));
    QVERIFY(state.isBitmapHiResMode());

    ServerPreview preview;
    preview.setActiveState(&state);

    QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QTRY_VERIFY(connected_spy.count() == 1 && server.hasPendingConnections());

    QTcpSocket* const server_socket = server.nextPendingConnection();
    QVERIFY(server_socket != nullptr);
    MockContikiPreviewServer contiki(server_socket, /*auto_pong=*/true, &server);

    // 1. onConnected() in Bitmap Hi-Res must transmit zero bytes.
    QCoreApplication::processEvents();
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 2. Incremental updates and explicit sync slots in Bitmap Hi-Res must transmit zero bytes.
    state.tilePaint(0, QPoint(0, 0), State::PEN_MULTICOLOR1);
    state.setColorForPen(State::PEN_MULTICOLOR1, 7);
    preview.requestFullSync();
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
    preview.requestFullSync();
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
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    QVERIFY(!contiki.packets().empty());
    QCOMPARE(contiki.packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(contiki.packets().front().address_or_index, static_cast<uint16_t>(0U));

    contiki.ClearRecordedPackets();
    preview.requestFullSync();
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QVERIFY(contiki.max_observed_window_bytes() <= VCHAR64_SERVER_BUFFER_SIZE);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecInterleavedMax255Enforcement()
{
    ClipboardPayload valid_payload;
    valid_payload.type = State::CopyRange::TILES;
    valid_payload.offset = 0;
    valid_payload.blockSize = 1;
    valid_payload.skip = 0;
    valid_payload.count = 1;
    valid_payload.sourceRowWidth = 1;
    valid_payload.tileProperties = State::TileProperties { QSize(2, 1), 255, State::TILE_LAYOUT_FORMULA, 0 };
    valid_payload.charset = State::makeDefaultCharsetBuffer(512);
    valid_payload.tileColors = State::makeDefaultTileColorsBuffer(512);
    valid_payload.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(512);

    const QByteArray encoded_valid = ClipboardCodec::serialize(valid_payload);
    const vchar64::Result<ClipboardPayload> decoded_valid = ClipboardCodec::deserialize(encoded_valid);
    QVERIFY2(decoded_valid.isOk(), decoded_valid.isOk() ? "" : qPrintable(decoded_valid.error().detail));
    QCOMPARE(decoded_valid.value().tileProperties.interleaved, 255);

    ClipboardPayload invalid_payload = valid_payload;
    invalid_payload.tileProperties.interleaved = 256;
    const QByteArray encoded_invalid = ClipboardCodec::serialize(invalid_payload);
    const vchar64::Result<ClipboardPayload> decoded_invalid = ClipboardCodec::deserialize(encoded_invalid);
    QVERIFY(!decoded_invalid.isOk());
    QCOMPARE(decoded_invalid.error().code, vchar64::ErrorCode::InvalidDimensions);
}

void TestClipboardAndNetwork::testServerPreviewFlushesQueuedTextPacketsWhenEnteringBitmapMode()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));

    State state;
    QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

    ServerPreview preview;
    preview.setActiveState(&state);

    QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QTRY_VERIFY(connected_spy.count() == 1 && server.hasPendingConnections());

    QTcpSocket* const server_socket = server.nextPendingConnection();
    QVERIFY(server_socket != nullptr);
    // Manual PONG mode holds backpressure so Text packets accumulate in _txQueue.
    MockContikiPreviewServer contiki(server_socket, /*auto_pong=*/false, &server);

    QTRY_VERIFY(preview.isAwaitingPong() && !contiki.pending_pong_tokens().empty());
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
    contiki.ClearRecordedPackets();
    for (const uint8_t token : contiki.pending_pong_tokens()) {
        contiki.SendPong(token);
    }
    QTRY_VERIFY(!preview.isAwaitingPong());
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));

    // 2. Return to Text Hi-Res (layout_or_buffers_changed queues charset/screen packets and triggers PING),
    //    call requestFullSync() while awaiting PONG to set _fullSyncPending = true,
    //    then transition directly to Bitmap Multicolor and invoke requestFullSync().
    const size_t prior_pings = contiki.pending_pong_tokens().size();
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    QTRY_VERIFY(preview.isAwaitingPong() && contiki.pending_pong_tokens().size() > prior_pings);
    QVERIFY(!contiki.packets().empty());
    QCOMPARE(contiki.packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
    QCOMPARE(contiki.packets().front().address_or_index, static_cast<uint16_t>(0U));
    preview.requestFullSync();
    QVERIFY(preview.isFullSyncPending());

    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    preview.requestFullSync();
    QCOMPARE(preview.queuedBytes(), static_cast<size_t>(0));
    QVERIFY(!preview.isFullSyncPending());

    contiki.ClearRecordedPackets();
    contiki.SendPong(contiki.pending_pong_tokens().back());
    QTRY_VERIFY(!preview.isAwaitingPong());
    // Graceful TCP FIN fence: peer observes disconnect only after every preceding byte is delivered.
    preview.disconnectPreview();
    QTRY_COMPARE(server_socket->state(), QAbstractSocket::UnconnectedState);
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));
    QCOMPARE(contiki.packets().size(), static_cast<size_t>(0));
}

void TestClipboardAndNetwork::testClipboardCodec32x32ArbitraryRoundTripAndPaste()
{
    constexpr size_t kTileArea = 32U * 32U;

    State source_state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(2048);
    // Seed distinctive bytes in the four corner glyph slots used by tiles 0 and 1.
    std::fill_n(charset.data() + 10U * 8U, 8U, uint8_t { 0x11U });
    std::fill_n(charset.data() + 500U * 8U, 8U, uint8_t { 0x22U });
    std::fill_n(charset.data() + 1000U * 8U, 8U, uint8_t { 0x33U });
    std::fill_n(charset.data() + 2047U * 8U, 8U, uint8_t { 0x44U });

    State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(4);
    tile_colors = { 0x05U, 0x09U, 0x02U, 0x0CU };
    State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(4);
    tile_screen_colors = { 0x12U, 0x34U, 0x56U, 0x78U };

    std::vector<uint16_t> tile_table(4U * kTileArea, uint16_t { 0U });
    // Tile 0 corners.
    tile_table[0U] = 10U;
    tile_table[31U] = 500U;
    tile_table[31U * 32U] = 1000U;
    tile_table[31U * 32U + 31U] = 2047U;
    // Tile 1 corners.
    tile_table[kTileArea + 0U] = 2047U;
    tile_table[kTileArea + 31U] = 1000U;
    tile_table[kTileArea + 31U * 32U] = 500U;
    tile_table[kTileArea + 31U * 32U + 31U] = 10U;

    QVERIFY(source_state.assignImportedBuffers(
        charset,
        tile_colors,
        QSize(4, 1),
        { State::MapBuffer { 0U, 1U, 2U, 3U } },
        { },
        State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
        tile_table,
        State::CHARACTER_MODE_BITMAP_HIRES,
        tile_screen_colors,
        { State::ScreenColorMapBuffer(4U, State::kDefaultScreenColor) }));

    State::CopyRange range { };
    range.offset = 0;
    range.blockSize = 2;
    range.skip = 0;
    range.count = 1;
    range.sourceRowWidth = 2;
    range.type = State::CopyRange::TILES;
    range.tileProperties = source_state.tileProperties();

    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(source_state, range);
    const QByteArray wire = ClipboardCodec::serialize(payload);
    const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(wire);
    QVERIFY2(decoded_result.isOk(), decoded_result.isOk() ? "" : qPrintable(decoded_result.error().detail));

    const ClipboardPayload& decoded = decoded_result.value();
    QCOMPARE(decoded.tileProperties, source_state.tileProperties());
    QCOMPARE(decoded.tileTable, tile_table);
    QCOMPARE(decoded.charset, charset);
    QCOMPARE(decoded.tileColors.size(), static_cast<size_t>(State::kMaxArbitraryTiles));
    QCOMPARE(decoded.tileColors[0U], uint8_t { 0x05U });
    QCOMPARE(decoded.tileColors[1U], uint8_t { 0x09U });
    QCOMPARE(decoded.tileScreenColors, tile_screen_colors);

    // Paste copied tiles 0..1 into destination tiles 2..3 of a seeded 32x32 Arbitrary Bitmap State.
    State target_state;
    QVERIFY(target_state.assignImportedBuffers(
        State::makeDefaultCharsetBuffer(2048),
        State::makeDefaultTileColorsBuffer(4),
        QSize(4, 1),
        { State::MapBuffer { 0U, 1U, 2U, 3U } },
        { },
        State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 4 },
        std::vector<uint16_t>(4U * kTileArea, uint16_t { 1U }),
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::makeDefaultTileScreenColorsBuffer(4),
        { State::ScreenColorMapBuffer(4U, State::kDefaultScreenColor) }));
    target_state.clearUndoStack();

    const State::CharsetBuffer target_charset_before = target_state.charset();
    const std::vector<uint16_t> target_table_before = target_state.tileTable();

    target_state.paste(2, decoded);
    QCOMPARE(target_state.getTileCharIndex(2, 0, 0), 10);
    QCOMPARE(target_state.getTileCharIndex(2, 31, 0), 500);
    QCOMPARE(target_state.getTileCharIndex(2, 0, 31), 1000);
    QCOMPARE(target_state.getTileCharIndex(2, 31, 31), 2047);
    QCOMPARE(target_state.getTileCharIndex(3, 0, 0), 2047);
    QCOMPARE(target_state.getTileCharIndex(3, 31, 31), 10);
    QCOMPARE(target_state.charset()[2047U * 8U], uint8_t { 0x44U });
    QCOMPARE(target_state.tileColors()[2U], uint8_t { 0x05U });
    QCOMPARE(target_state.tileColors()[3U], uint8_t { 0x09U });
    QCOMPARE(target_state.getScreenColorForTile(2), uint8_t { 0x12U });
    QCOMPARE(target_state.getScreenColorForTile(3), uint8_t { 0x34U });

    target_state.undo();
    QCOMPARE(target_state.charset(), target_charset_before);
    QCOMPARE(target_state.tileTable(), target_table_before);

    target_state.redo();
    QCOMPARE(target_state.getTileCharIndex(2, 31, 31), 2047);
    QCOMPARE(target_state.charset()[2047U * 8U], uint8_t { 0x44U });

    // Invalid (33, 1) and (1, 33) envelopes must be rejected with ErrorCode::InvalidDimensions.
    for (const QSize bad_size : { QSize(State::MAX_TILE_WIDTH + 1, 1), QSize(1, State::MAX_TILE_HEIGHT + 1) }) {
        ClipboardPayload invalid_payload = payload;
        invalid_payload.tileProperties.size = bad_size;
        const QByteArray invalid_wire = ClipboardCodec::serialize(invalid_payload);
        const vchar64::Result<ClipboardPayload> invalid_result = ClipboardCodec::deserialize(invalid_wire);
        QVERIFY(!invalid_result.isOk());
        QCOMPARE(invalid_result.error().code, vchar64::ErrorCode::InvalidDimensions);
    }
}

void TestClipboardAndNetwork::testC64PreviewBuilders32x13And32x32BoundsSafety()
{
    // (1) 32x13 Arbitrary Text State (exact fit in C64 preview rows 12..24, cols 0..31):
    //     tile 0 fills rows 12..24 cols 0..31, cols 32..39 remain 0x20, tile 1 is not placed.
    {
        constexpr int kTileWidth = 32;
        constexpr int kTileHeight = 13;
        constexpr size_t kTileArea = static_cast<size_t>(kTileWidth * kTileHeight);

        State state;
        std::vector<uint16_t> tile_table(2U * kTileArea, uint16_t { 0x41U });
        for (size_t i = 0U; i < kTileArea; ++i) {
            tile_table[i] = static_cast<uint16_t>((i + 1U) & 0xFFU);
            tile_table[kTileArea + i] = uint16_t { 0xEEU };
        }
        tile_table[0U] = 0x11U; // (0, 0)
        tile_table[31U] = 0x22U; // (31, 0)
        tile_table[12U * 32U] = 0x33U; // (0, 12)
        tile_table[12U * 32U + 31U] = 0x44U; // (31, 12)

        State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
        colors[0U] = 5U;
        colors[1U] = 7U;
        QVERIFY(state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            colors,
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            State::TileProperties { QSize(kTileWidth, kTileHeight), 1, State::TILE_LAYOUT_ARBITRARY, 2 },
            tile_table,
            State::CHARACTER_MODE_HIRES));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(state);
        for (int row = 0; row < kTileHeight; ++row) {
            for (int col = 0; col < kTileWidth; ++col) {
                const size_t screen_offset = static_cast<size_t>((vchar64::kC64TileStartRow + row) * vchar64::kC64ScreenCols + col);
                const uint8_t expected_char = static_cast<uint8_t>(tile_table[static_cast<size_t>(row * kTileWidth + col)] & 0xFFU);
                QCOMPARE(screen[screen_offset], expected_char);
            }
            for (int col = kTileWidth; col < vchar64::kC64ScreenCols; ++col) {
                const size_t screen_offset = static_cast<size_t>((vchar64::kC64TileStartRow + row) * vchar64::kC64ScreenCols + col);
                QCOMPARE(screen[screen_offset], uint8_t { 0x20U });
            }
        }

        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
        for (int row = 0; row < kTileHeight; ++row) {
            for (int col = 0; col < kTileWidth; ++col) {
                const size_t screen_offset = static_cast<size_t>((vchar64::kC64TileStartRow + row) * vchar64::kC64ScreenCols + col);
                QCOMPARE(color_ram[screen_offset], uint8_t { 0x05U });
            }
            for (int col = kTileWidth; col < vchar64::kC64ScreenCols; ++col) {
                const size_t screen_offset = static_cast<size_t>((vchar64::kC64TileStartRow + row) * vchar64::kC64ScreenCols + col);
                QCOMPARE(color_ram[screen_offset], uint8_t { 0x08U });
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
        for (int row = 0; row < vchar64::kC64CharsetRows; ++row) {
            for (int col = 0; col < vchar64::kC64CharsetCols; ++col) {
                const size_t screen_offset = static_cast<size_t>(row * vchar64::kC64ScreenCols + col);
                QCOMPARE(screen[screen_offset], static_cast<uint8_t>(row * vchar64::kC64CharsetCols + col));
            }
        }
        for (size_t screen_offset = vchar64::kC64TileRegionOffset; screen_offset < vchar64::kC64ScreenBytes; ++screen_offset) {
            QCOMPARE(screen[screen_offset], uint8_t { 0x20U });
        }

        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
        for (size_t screen_offset = vchar64::kC64TileRegionOffset; screen_offset < vchar64::kC64ScreenBytes; ++screen_offset) {
            QCOMPARE(color_ram[screen_offset], uint8_t { 0x08U });
        }
    }

    // (3) 32x32 Formulaic TileProperties (1,024 > 256 -> max_tiles = 0, zero div-by-zero)
    //     and (4) invalid 33x1 / 1x33 TileProperties -> rows 12..24 remain clean 0x20.
    for (const QSize size : {
             QSize(32, 32),
             QSize(State::MAX_TILE_WIDTH + 1, 1),
             QSize(1, State::MAX_TILE_HEIGHT + 1),
         }) {
        const State::TileProperties tile_properties { size, 1, State::TILE_LAYOUT_FORMULA, 0 };
        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(tile_properties);
        for (size_t screen_offset = vchar64::kC64TileRegionOffset; screen_offset < vchar64::kC64ScreenBytes; ++screen_offset) {
            QCOMPARE(screen[screen_offset], uint8_t { 0x20U });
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
    const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
    QCOMPARE(color_ram[1U], uint8_t { 0x03U });
    QCOMPARE(color_ram[2U], uint8_t { 0x0AU });
    const size_t tile0_col0 = static_cast<size_t>(vchar64::kC64TileStartRow * vchar64::kC64ScreenCols + 0);
    const size_t tile0_col1 = static_cast<size_t>(vchar64::kC64TileStartRow * vchar64::kC64ScreenCols + 1);
    QCOMPARE(color_ram[tile0_col0], uint8_t { 0x03U });
    QCOMPARE(color_ram[tile0_col1], uint8_t { 0x0AU });

    // Verify ServerPreview emits TYPE_SET_MEM to $D800 on charColorUpdated in PER_CHAR_DEF.
    LoopbackPreviewHarness harness;
    QVERIFY(harness.ConnectWithState(&state));
    ServerPreview& preview = harness.preview;
    MockContikiPreviewServer& mock_server = *harness.contiki;
    mock_server.ClearRecordedPackets();

    // Update char 2's color via undoable API -> emits charColorUpdated(2) -> sends exactly 2 $D800 TYPE_SET_MEM packets.
    state.setColorForPenForChar(State::PEN_FOREGROUND, 0x0EU, 2);
    preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && mock_server.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));

    int charset_color_mem_count = 0;
    int tile_color_mem_count = 0;
    for (const ParsedWirePacket& packet : mock_server.packets()) {
        if (packet.type == TYPE_SET_MEM && packet.address_or_index == 0xD800U) {
            ++charset_color_mem_count;
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(2)), uint8_t { 0x0EU });
        }
        if (packet.type == TYPE_SET_MEM
            && packet.address_or_index == static_cast<uint16_t>(0xD800U + vchar64::kC64TileRegionOffset)) {
            ++tile_color_mem_count;
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(0)), uint8_t { 0x03U });
            QCOMPARE(static_cast<uint8_t>(packet.payload.at(1)), uint8_t { 0x0EU });
        }
    }
    QCOMPARE(charset_color_mem_count, 1);
    QCOMPARE(tile_color_mem_count, 1);

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecCharsMetadataPreservationAndBackCompat()
{
    // (1) CHARS round-trip with _charColors, _charScreenColors, and _charMaterials in v5 flags.
    State source_state;
    source_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    source_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    source_state.setCharColorDirect(4, 0x0CU);
    source_state.setCharScreenColorDirect(4, 0x72U);
    source_state.setCharMaterialDirect(4, 0x0BU);
    State::CharsetBuffer source_charset = source_state.charset();
    std::fill_n(source_charset.data() + 4U * 8U, 8U, uint8_t { 0xA5U });
    source_state.setCharsetBytes(source_charset.data(), source_charset.size());

    State::CopyRange range { };
    range.type = State::CopyRange::CHARS;
    range.offset = 4;
    range.blockSize = 1;
    range.skip = 0;
    range.count = 1;

    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(source_state, range);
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

    // Paste into destination State at char 10 and verify Undo/Redo.
    State target_state;
    target_state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    target_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    target_state.clearUndoStack();
    target_state.paste(10, decoded.value());
    QCOMPARE(target_state.charset()[10U * 8U], uint8_t { 0xA5U });
    QCOMPARE(target_state.charColors()[10], uint8_t { 0x0CU });
    QCOMPARE(target_state.getScreenColorForChar(10), uint8_t { 0x72U });
    QCOMPARE(target_state.getCharMaterial(10), uint8_t { 0x0BU });
    target_state.undo();
    QCOMPARE(target_state.charColors()[10], State::TILE_COLORS_DEFAULT);
    QCOMPARE(target_state.getCharMaterial(10), uint8_t { 0U });

    // (2) Backwards compatibility: v5 payload with flags == 0 (no char metadata) still deserializes cleanly.
    ClipboardPayload legacy_v5;
    legacy_v5.type = State::CopyRange::CHARS;
    legacy_v5.offset = 0;
    legacy_v5.blockSize = 1;
    legacy_v5.count = 1;
    const QByteArray legacy_wire = ClipboardCodec::serialize(legacy_v5);
    const vchar64::Result<ClipboardPayload> legacy_decoded = ClipboardCodec::deserialize(legacy_wire);
    QVERIFY(legacy_decoded.isOk());
    QVERIFY(legacy_decoded.value().charColors.empty());
    QVERIFY(legacy_decoded.value().charScreenColors.empty());
    QVERIFY(legacy_decoded.value().charMaterials.empty());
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
    const vchar64::Result<ClipboardPayload> bad_offset_result = ClipboardCodec::deserialize(wire_bad_offset);
    QVERIFY(!bad_offset_result.isOk());
    QCOMPARE(bad_offset_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

    ClipboardPayload tight_bad_skip = tight_bad_offset;
    tight_bad_skip.offset = 0;
    tight_bad_skip.skip = 1; // invalid for tight payload
    const QByteArray wire_bad_skip = ClipboardCodec::serialize(tight_bad_skip);
    const vchar64::Result<ClipboardPayload> bad_skip_result = ClipboardCodec::deserialize(wire_bad_skip);
    QVERIFY(!bad_skip_result.isOk());
    QCOMPARE(bad_skip_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

    // Valid tight payload (offset == 0, skip == 0) still deserializes cleanly.
    ClipboardPayload tight_valid = tight_bad_offset;
    tight_valid.offset = 0;
    tight_valid.skip = 0;
    const QByteArray wire_valid = ClipboardCodec::serialize(tight_valid);
    const vchar64::Result<ClipboardPayload> valid_result = ClipboardCodec::deserialize(wire_valid);
    QVERIFY(valid_result.isOk());
    QCOMPARE(valid_result.value().mapCells, tight_valid.mapCells);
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
        QVERIFY(harness1.ConnectWithState(&state));

        QTcpServer server2;
        QVERIFY(server2.listen(QHostAddress::LocalHost, 0));

        QSignalSpy disconnected_spy(&harness1.preview, &ServerPreview::previewDisconnected);
        QSignalSpy connected_spy(&harness1.preview, &ServerPreview::previewConnected);
        harness1.preview.connectPreview(QStringLiteral("127.0.0.1"), server2.serverPort());

        QTRY_VERIFY(server2.hasPendingConnections() && connected_spy.count() == 1);
        QCOMPARE(disconnected_spy.count(), 1);
        QTcpSocket* const second_socket = server2.nextPendingConnection();
        QVERIFY(second_socket != nullptr);
        MockContikiPreviewServer contiki2(second_socket, /*auto_pong=*/true, &server2);
        QTRY_VERIFY(contiki2.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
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

    // 5. PONG watchdog timeout aborts stalled peer and emits previewError + previewDisconnected.
    {
        State state;
        LoopbackPreviewHarness harness;
        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        harness.preview.setPongTimeoutMs(100);
        QVERIFY(harness.ConnectWithState(&state, /*auto_pong=*/false, /*wait_initial_sync=*/false));
        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }

    // 6. Fragmented 1-byte TYPE_PONG and stale/mismatched token handling.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state, /*auto_pong=*/false, /*wait_initial_sync=*/false));
        QTRY_VERIFY(harness.preview.isAwaitingPong() && !harness.contiki->pending_pong_tokens().empty());

        const uint8_t expected_token = harness.contiki->pending_pong_tokens().front();
        // Send a stale/wrong token first -> wait deterministically for loopback receipt,
        // then verify it was ignored (still awaiting PONG).
        harness.contiki->SendPong(static_cast<uint8_t>(expected_token ^ 0xFFU));
        if (harness.server_socket->bytesToWrite() > 0) {
            QVERIFY(harness.server_socket->waitForBytesWritten(1000));
        }
        QTRY_COMPARE(harness.preview.rxBytesReceived(), uint64_t { 2U });
        QVERIFY(harness.preview.isAwaitingPong());
        QCOMPARE(harness.contiki->pending_pong_tokens().size(), static_cast<size_t>(1U));

        // Send the real TYPE_PONG split across two 1-byte TCP writes.
        const char type_byte = static_cast<char>(TYPE_PONG);
        const char token_byte = static_cast<char>(expected_token);
        harness.server_socket->write(&type_byte, 1);
        harness.server_socket->flush();
        if (harness.server_socket->bytesToWrite() > 0) {
            QVERIFY(harness.server_socket->waitForBytesWritten(1000));
        }
        QTRY_COMPARE(harness.preview.rxBytesReceived(), uint64_t { 3U });
        QVERIFY(harness.preview.isAwaitingPong());
        QCOMPARE(harness.contiki->pending_pong_tokens().size(), static_cast<size_t>(1U));

        harness.server_socket->write(&token_byte, 1);
        harness.server_socket->flush();
        QTRY_VERIFY(harness.contiki->pending_pong_tokens().size() >= 2U);

        harness.contiki->SetAutoPong(true);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        harness.preview.disconnectPreview();
    }

    // 7. Invalid peer wire byte and inbound >64-byte flood both abort immediately with previewError.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));

        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        const char invalid_byte = static_cast<char>(0xFFU);
        harness.server_socket->write(&invalid_byte, 1);
        harness.server_socket->flush();

        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));

        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QByteArray flood;
        flood.reserve(80);
        for (int i = 0; i < 40; ++i) {
            flood.append(static_cast<char>(TYPE_PONG));
            flood.append(static_cast<char>(i & 0xFF));
        }
        harness.server_socket->write(flood);
        harness.server_socket->flush();

        QTRY_VERIFY(error_spy.count() >= 1 && disconnected_spy.count() >= 1);
        QVERIFY(!harness.preview.isConnected());
    }

    // 8. Destroying the bound State mid-session cleanly detaches ServerPreview without dangling pointer UB.
    {
        auto owned_state = std::make_unique<State>();
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(owned_state.get()));
        harness.contiki->ClearRecordedPackets();

        owned_state.reset();
        QCOMPARE(harness.preview.activeState(), nullptr);
        harness.preview.requestFullSync();
        harness.preview.charsetUpdated();
        // Graceful TCP FIN fence guarantees zero bytes arrived prior to disconnect.
        harness.preview.disconnectPreview();
        QTRY_COMPARE(harness.server_socket->state(), QAbstractSocket::UnconnectedState);
        QVERIFY(harness.contiki->packets().empty());
    }

    // 9. Leaving ECM -> Hi-Res AND leaving Bitmap -> Hi-Res both trigger a full resync (sending chars 128..255).
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));
        QVERIFY(!harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U));

        harness.contiki->ClearRecordedPackets();
        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U)
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        harness.preview.disconnectPreview();
    }
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_HIRES);
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state, /*auto_pong=*/true, /*wait_initial_sync=*/false));
        QCoreApplication::processEvents();
        QVERIFY(harness.contiki->packets().empty());

        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 128U)
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        QVERIFY(!harness.contiki->packets().empty());
        QCOMPARE(harness.contiki->packets().front().type, static_cast<uint8_t>(TYPE_SET_CHARS));
        QCOMPARE(harness.contiki->packets().front().address_or_index, static_cast<uint16_t>(0U));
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
    QVERIFY(harness.ConnectWithState(&state));
    harness.contiki->ClearRecordedPackets();

    // Selecting different tiles in PER_TILE mode emits colorPropertiesUpdated(PEN_FOREGROUND)
    // for UI swatches, but Color RAM has not changed -> zero TYPE_SET_MEM packets transmitted.
    state.setTileIndex(1);
    state.setTileIndex(2);
    harness.preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
    QTRY_VERIFY(
        !harness.preview.isAwaitingPong()
        && harness.preview.queuedBytes() == 0U
        && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
    QVERIFY(!harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    QVERIFY(!harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD9E0U));

    // Mutating tile 2's actual color changes Color RAM -> TYPE_SET_MEM is transmitted.
    state.setColorForPen(State::PEN_FOREGROUND, 7);
    QTRY_VERIFY(
        !harness.preview.isAwaitingPong()
        && harness.preview.queuedBytes() == 0U
        && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));
    harness.preview.disconnectPreview();
}

void TestClipboardAndNetwork::testClipboardCodecV5AdversarialRejection()
{
    // Wire header layout for v5:
    //   [0..7]   magic (8 B)
    //   [8..11]  version = 5 (quint32 LE)
    //   [12..47] type, offset, blockSize, skip, count, sourceRowWidth, tile_width, tile_height, interleaved (9 x qint32 LE)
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
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    {
        QByteArray bad = valid_tiles;
        bad[kFlagsOffset] = static_cast<char>(0x02U); // CHAR_COLORS bit illegal on TILES
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    {
        QByteArray bad = valid_map;
        bad[kFlagsOffset] = static_cast<char>(0x01U); // SCREEN_COLORS flag illegal on MAP
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2. Invalid wire_charset_bytes: != 0 on MAP; 0, non-multiple of 8, or > 32768 on CHARS/TILES.
    {
        QByteArray bad = valid_map;
        qToLittleEndian<quint32>(8U, reinterpret_cast<uchar*>(bad.data() + kCharsetBytesOffset));
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
    for (const quint32 bad_charset_bytes : { 0U, 13U, static_cast<quint32>(State::kMaxBitmapChars * 8 + 8) }) {
        QByteArray bad = valid_chars;
        qToLittleEndian<quint32>(bad_charset_bytes, reinterpret_cast<uchar*>(bad.data() + kCharsetBytesOffset));
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 3. Out-of-bounds 16-bit tileTable char index (>= char_count = 256) rejected.
    {
        QByteArray bad = valid_tiles;
        // Last 2 bytes of valid_tiles hold tileTable[3] (16-bit LE).
        qToLittleEndian<quint16>(256U, reinterpret_cast<uchar*>(bad.data() + bad.size() - 2));
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 4. Mismatched MAP screen_color_bytes (!= 0 && != expected_cell_count = 4) rejected.
    {
        QByteArray bad = valid_map;
        // Trailer layout at end of valid_map: [screen_color_bytes:4B][screen_colors:4B]
        const qsizetype screen_count_offset = bad.size() - 8;
        qToLittleEndian<quint32>(3U, reinterpret_cast<uchar*>(bad.data() + screen_count_offset));
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 5. Trailing garbage byte appended to CHARS and MAP payloads rejected.
    {
        QByteArray bad = valid_chars;
        bad.append('\xEE');
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::FileTooSmall);
    }
    {
        QByteArray bad = valid_map;
        bad.append('\xEE');
        const vchar64::Result<ClipboardPayload> decoded_result = ClipboardCodec::deserialize(bad);
        QVERIFY(!decoded_result.isOk());
        QCOMPARE(decoded_result.error().code, vchar64::ErrorCode::FileTooSmall);
    }
}

void TestClipboardAndNetwork::testC64PreviewBuildersFormulaSheetAndOutOfBoundsFallback()
{
    // 1. Asymmetric 2x3 tiles on a 16-column 2D Charset Sheet (8 tiles/row x 5 rows = 40 tiles)
    //    verifies row stride, X/Y sub-cell addressing, State/TileProperties overload parity,
    //    and per-tile Color RAM lookup.
    {
        const State::TileProperties sheet_2x3 {
            QSize(2, 3),
            16,
            State::TILE_LAYOUT_FORMULA_SHEET,
            0,
        };

        State state;
        QVERIFY(state.setTilePropertiesDirect(sheet_2x3));
        QCOMPARE(state.maxTiles(), 40);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        for (int tile_index = 0; tile_index < 40; ++tile_index) {
            state.setTileColorDirect(tile_index, static_cast<uint8_t>((tile_index % 7) + 1));
        }

        const vchar64::C64ScreenBuffer screen_from_properties = vchar64::buildC64PreviewScreen(sheet_2x3);
        const vchar64::C64ScreenBuffer screen_from_state = vchar64::buildC64PreviewScreen(state);
        QCOMPARE(screen_from_state, screen_from_properties);

        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);

        // Tile 0 (sheet col 0, row 0) -> preview rows 12..14, cols 0..1.
        QCOMPARE(screen_from_state[12U * 40U + 0U], uint8_t { 0x00U });
        QCOMPARE(screen_from_state[12U * 40U + 1U], uint8_t { 0x01U });
        QCOMPARE(screen_from_state[13U * 40U + 0U], uint8_t { 0x10U });
        QCOMPARE(screen_from_state[13U * 40U + 1U], uint8_t { 0x11U });
        QCOMPARE(screen_from_state[14U * 40U + 0U], uint8_t { 0x20U });
        QCOMPARE(screen_from_state[14U * 40U + 1U], uint8_t { 0x21U });

        // Tile 1 (sheet col 1, row 0) -> preview rows 12..14, cols 2..3.
        QCOMPARE(screen_from_state[12U * 40U + 2U], uint8_t { 0x02U });
        QCOMPARE(screen_from_state[12U * 40U + 3U], uint8_t { 0x03U });
        QCOMPARE(screen_from_state[13U * 40U + 2U], uint8_t { 0x12U });
        QCOMPARE(screen_from_state[13U * 40U + 3U], uint8_t { 0x13U });
        QCOMPARE(screen_from_state[14U * 40U + 2U], uint8_t { 0x22U });
        QCOMPARE(screen_from_state[14U * 40U + 3U], uint8_t { 0x23U });

        // Tile 9 (sheet col 1, row 1) -> preview rows 12..14, cols 18..19; color = (9 % 7) + 1 = 3.
        QCOMPARE(screen_from_state[12U * 40U + 18U], uint8_t { 0x32U });
        QCOMPARE(screen_from_state[12U * 40U + 19U], uint8_t { 0x33U });
        QCOMPARE(screen_from_state[13U * 40U + 18U], uint8_t { 0x42U });
        QCOMPARE(screen_from_state[13U * 40U + 19U], uint8_t { 0x43U });
        QCOMPARE(screen_from_state[14U * 40U + 18U], uint8_t { 0x52U });
        QCOMPARE(screen_from_state[14U * 40U + 19U], uint8_t { 0x53U });
        QCOMPARE(color_ram[12U * 40U + 18U], uint8_t { 3U });
        QCOMPARE(color_ram[14U * 40U + 19U], uint8_t { 3U });
        // Charset region row 2, col 19 == char 0x53 belongs to tile 9 -> color 3.
        QCOMPARE(color_ram[2U * 40U + 19U], uint8_t { 3U });

        // Tile 16 wraps to preview band 1 (rows 15..17, cols 0..1) from sheet col 0, row 2.
        QCOMPARE(screen_from_state[15U * 40U + 0U], uint8_t { 0x60U });
        QCOMPARE(screen_from_state[17U * 40U + 1U], uint8_t { 0x81U });

        // Tile 39 (last tile: sheet col 7, row 4) -> preview rows 18..20, cols 14..15; color = 5.
        QCOMPARE(screen_from_state[18U * 40U + 14U], uint8_t { 0xCEU });
        QCOMPARE(screen_from_state[18U * 40U + 15U], uint8_t { 0xCFU });
        QCOMPARE(screen_from_state[19U * 40U + 14U], uint8_t { 0xDEU });
        QCOMPARE(screen_from_state[19U * 40U + 15U], uint8_t { 0xDFU });
        QCOMPARE(screen_from_state[20U * 40U + 14U], uint8_t { 0xEEU });
        QCOMPARE(screen_from_state[20U * 40U + 15U], uint8_t { 0xEFU });
        QCOMPARE(color_ram[18U * 40U + 14U], uint8_t { 5U });
        QCOMPARE(color_ram[20U * 40U + 15U], uint8_t { 5U });

        // Unused columns and trailing preview rows remain PETSCII space (0x20) / default color (0x08).
        for (int row = 12; row < 18; ++row) {
            for (int col = 32; col < vchar64::kC64ScreenCols; ++col) {
                const size_t offset = static_cast<size_t>(row * vchar64::kC64ScreenCols + col);
                QCOMPARE(screen_from_state[offset], uint8_t { 0x20U });
                QCOMPARE(color_ram[offset], uint8_t { 0x08U });
            }
        }
        for (int row = 18; row < 21; ++row) {
            for (int col = 16; col < vchar64::kC64ScreenCols; ++col) {
                const size_t offset = static_cast<size_t>(row * vchar64::kC64ScreenCols + col);
                QCOMPARE(screen_from_state[offset], uint8_t { 0x20U });
                QCOMPARE(color_ram[offset], uint8_t { 0x08U });
            }
        }
        for (size_t offset = 21U * 40U; offset < vchar64::kC64ScreenBytes; ++offset) {
            QCOMPARE(screen_from_state[offset], uint8_t { 0x20U });
            QCOMPARE(color_ram[offset], uint8_t { 0x08U });
        }
    }

    // 2. Out-of-bounds sheet sub-cells (2x3 tile on a 128-column sheet: row 2 addresses
    //    chars 256..257 >= 256) fall back cleanly to 0x20U PETSCII space.
    {
        const State::TileProperties overflow_sheet {
            QSize(2, 3),
            128,
            State::TILE_LAYOUT_FORMULA_SHEET,
            0,
        };
        State overflow_state;
        QVERIFY(overflow_state.setTilePropertiesDirect(overflow_sheet));
        QCOMPARE(overflow_state.maxTiles(), 1);

        const vchar64::C64ScreenBuffer screen_from_properties = vchar64::buildC64PreviewScreen(overflow_sheet);
        const vchar64::C64ScreenBuffer screen_from_state = vchar64::buildC64PreviewScreen(overflow_state);
        QCOMPARE(screen_from_state, screen_from_properties);

        QCOMPARE(screen_from_state[12U * 40U + 0U], uint8_t { 0x00U });
        QCOMPARE(screen_from_state[12U * 40U + 1U], uint8_t { 0x01U });
        QCOMPARE(screen_from_state[13U * 40U + 0U], uint8_t { 0x80U });
        QCOMPARE(screen_from_state[13U * 40U + 1U], uint8_t { 0x81U });
        // Sub-row 2 exceeds the 256-glyph charset -> formulaTileCharIndex returns -1 -> 0x20U space.
        QCOMPARE(screen_from_state[14U * 40U + 0U], uint8_t { 0x20U });
        QCOMPARE(screen_from_state[14U * 40U + 1U], uint8_t { 0x20U });

        for (int row = 12; row < 15; ++row) {
            for (int col = 2; col < vchar64::kC64ScreenCols; ++col) {
                const size_t offset = static_cast<size_t>(row * vchar64::kC64ScreenCols + col);
                QCOMPARE(screen_from_state[offset], uint8_t { 0x20U });
            }
        }
        for (size_t offset = 15U * 40U; offset < vchar64::kC64ScreenBytes; ++offset) {
            QCOMPARE(screen_from_state[offset], uint8_t { 0x20U });
        }
    }

    // 3. Invalid 2D sheet geometry (stride < tile_width or stride > kMaxInterleaved) leaves
    //    the entire tile preview region clean 0x20U PETSCII space.
    for (const State::TileProperties& invalid_sheet : {
             State::TileProperties { QSize(4, 2), 3, State::TILE_LAYOUT_FORMULA_SHEET, 0 },
             State::TileProperties { QSize(2, 3), State::kMaxInterleaved + 1, State::TILE_LAYOUT_FORMULA_SHEET, 0 },
         }) {
        const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(invalid_sheet);
        for (size_t offset = vchar64::kC64TileRegionOffset; offset < vchar64::kC64ScreenBytes; ++offset) {
            QCOMPARE(screen[offset], uint8_t { 0x20U });
        }
    }
}

void TestClipboardAndNetwork::testC64PreviewColorRamArbitraryBeyond256TilesBoundsSafety()
{
    // Regression for CL-01 (vchar64_net layer): replaceTileset() with explicit
    // small tile colors followed by growing Arbitrary tiles beyond 256 must
    // keep `_tileColors` sized safely and `buildC64PreviewColorRam()` must
    // stay strictly within `tile_colors.size()`.
    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

    const State::TileProperties small_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 };
    std::vector<uint16_t> small_table(64U, 0U);
    for (size_t i = 0U; i < small_table.size(); ++i) {
        small_table[i] = static_cast<uint16_t>(i);
    }
    const State::TileColorsBuffer small_colors(64U, 4U);
    const State::ForegroundColorMode per_tile = State::FOREGROUND_COLOR_PER_TILE;
    state.replaceTileset(small_props, small_table, &small_colors, nullptr, &per_tile);
    QVERIFY(state.tileColors().size() >= static_cast<size_t>(State::kMaxArbitraryTiles));

    const State::TileProperties grown_props { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 512 };
    std::vector<uint16_t> grown_table(512U, 0U);
    grown_table[400] = 5U; // Map char 5 exclusively to tile 400 (> 256).
    QVERIFY(state.setTileTableDirect(grown_props, std::move(grown_table)));
    state.setTileColorDirect(400, 13U);

    const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
    // Top charset grid row 0, col 5 corresponds to char index 5 -> tile 400 -> color 13.
    QCOMPARE(color_ram[5U], uint8_t { 13U });
}

void TestClipboardAndNetwork::testServerPreviewDisconnectWhileConnectingEmitsDisconnected()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    ServerPreview preview;
    QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);
    QSignalSpy error_spy(&preview, &ServerPreview::previewError);

    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QVERIFY(preview.isConnecting());

    // Canceling an in-flight connection must emit previewDisconnected() once so
    // MainWindow resets "Cancel Connection" back to "Connect".
    preview.disconnectPreview();
    QCOMPARE(disconnected_spy.count(), 1);
    QCOMPARE(error_spy.count(), 0);
    QVERIFY(!preview.isConnecting());
    QVERIFY(!preview.isConnected());

    // Calling disconnectPreview() again while already disconnected must not emit spuriously.
    preview.disconnectPreview();
    QCOMPARE(disconnected_spy.count(), 1);
}

void TestClipboardAndNetwork::testServerPreviewBytesUpdatedOverflowAndAbortTransportReentrancy()
{
    // 1. Signed 32-bit int overflow guard in ServerPreview::bytesUpdated(1, INT_MAX):
    //    must clamp to max_bytes without UB and transmit chars 0..255.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state, /*auto_pong=*/true, /*wait_initial_sync=*/true));
        harness.contiki->ClearRecordedPackets();

        harness.preview.bytesUpdated(1, std::numeric_limits<int>::max());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&harness]() {
                int total_chars = 0;
                for (const ParsedWirePacket& pkt : harness.contiki->packets()) {
                    if (pkt.type == TYPE_SET_CHARS) {
                        total_chars += pkt.count;
                    }
                }
                return total_chars == 256;
            }(),
            3000);
    }

    // 2. abortTransport() detaches and aborts _socket BEFORE emitting previewError:
    //    (a) slot sees !isConnected() && !isConnecting(), and
    //    (b) re-entrantly invoking connectPreview() from previewError keeps the new socket alive.
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state, /*auto_pong=*/false, /*wait_initial_sync=*/false));
        QTRY_VERIFY(harness.preview.isAwaitingPong());

        QTcpServer reconnect_server;
        QVERIFY(reconnect_server.listen(QHostAddress::LocalHost, 0));

        bool observed_connected_in_slot = true;
        bool observed_connecting_in_slot = true;
        bool reconnected = false;
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QObject::connect(
            &harness.preview,
            &ServerPreview::previewError,
            &harness.preview,
            [&](const QString&) {
                observed_connected_in_slot = harness.preview.isConnected();
                observed_connecting_in_slot = harness.preview.isConnecting();
                if (!reconnected) {
                    reconnected = true;
                    harness.preview.connectPreview(
                        QStringLiteral("127.0.0.1"),
                        reconnect_server.serverPort());
                }
            });

        // Send an invalid wire byte from the stalled peer to trigger abortTransport().
        const char bad_byte = static_cast<char>(0xFFU);
        QCOMPARE(harness.server_socket->write(&bad_byte, 1), qint64 { 1 });
        QVERIFY(harness.server_socket->waitForBytesWritten(1000));

        QTRY_VERIFY(reconnected);
        QVERIFY(!observed_connected_in_slot);
        QVERIFY(!observed_connecting_in_slot);
        // The re-entrant connectPreview() socket must survive and complete its handshake
        // while previewDisconnected from the aborted previous socket is suppressed.
        QTRY_VERIFY_WITH_TIMEOUT(harness.preview.isConnected(), 2000);
        QCOMPARE(disconnected_spy.count(), 0);
        harness.preview.disconnectPreview();
    }
}

void TestClipboardAndNetwork::testAutoUpdaterNetworkWorkerResponsesAndLimits()
{
    struct StubResponseSpec {
        int http_status = 200;
        QNetworkReply::NetworkError error = QNetworkReply::NoError;
        QString error_string;
        QUrl final_url;
        std::vector<std::pair<QByteArray, QByteArray>> headers;
        std::vector<QByteArray> chunks;
        bool hang_without_finish = false;
    };

    class StubReply final : public QNetworkReply {
    public:
        StubReply(const QNetworkRequest& req, StubResponseSpec spec, QObject* parent)
            : QNetworkReply(parent)
            , _spec(std::move(spec))
        {
            setRequest(req);
            setUrl(_spec.final_url.isValid() ? _spec.final_url : req.url());
            setOperation(QNetworkAccessManager::GetOperation);
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, _spec.http_status);
            for (const auto& [name, value] : _spec.headers) {
                setRawHeader(name, value);
            }
            if (_spec.error != QNetworkReply::NoError) {
                setError(_spec.error, _spec.error_string);
            }
            open(QIODevice::ReadOnly);

            QMetaObject::invokeMethod(
                this,
                [this]() { deliverNextStep(); },
                Qt::QueuedConnection);
        }

        void abort() override
        {
            if (_aborted) {
                return;
            }
            _aborted = true;
            setError(QNetworkReply::OperationCanceledError, QStringLiteral("Aborted"));
            emit finished();
        }

        qint64 bytesAvailable() const override
        {
            return _buffer.size() + QNetworkReply::bytesAvailable();
        }

    protected:
        qint64 readData(char* data, qint64 max_size) override
        {
            if (_buffer.isEmpty() || max_size <= 0) {
                return 0;
            }
            const qint64 count = std::min<qint64>(max_size, _buffer.size());
            std::memcpy(data, _buffer.constData(), static_cast<size_t>(count));
            _buffer.remove(0, static_cast<qsizetype>(count));
            return count;
        }

    private:
        void deliverNextStep()
        {
            if (_aborted) {
                return;
            }
            if (_chunkIndex < _spec.chunks.size()) {
                _buffer.append(_spec.chunks[_chunkIndex++]);
                emit readyRead();
                QMetaObject::invokeMethod(
                    this,
                    [this]() { deliverNextStep(); },
                    Qt::QueuedConnection);
                return;
            }
            if (!_spec.hang_without_finish) {
                emit finished();
            }
        }

        StubResponseSpec _spec;
        QByteArray _buffer;
        size_t _chunkIndex = 0U;
        bool _aborted = false;
    };

    class StubQnam final : public QNetworkAccessManager {
    public:
        StubQnam(
            std::shared_ptr<std::vector<StubResponseSpec>> queue,
            std::shared_ptr<std::atomic<int>> live_count,
            QObject* parent)
            : QNetworkAccessManager(parent)
            , _queue(std::move(queue))
            , _liveCount(std::move(live_count))
        {
            if (_liveCount) {
                _liveCount->fetch_add(1, std::memory_order_relaxed);
            }
        }

        ~StubQnam() override
        {
            if (_liveCount) {
                _liveCount->fetch_sub(1, std::memory_order_relaxed);
            }
        }

    protected:
        QNetworkReply* createRequest(
            Operation,
            const QNetworkRequest& request,
            QIODevice*) override
        {
            StubResponseSpec spec;
            if (_queue && !_queue->empty()) {
                spec = std::move(_queue->front());
                _queue->erase(_queue->begin());
            }
            return new StubReply(request, std::move(spec), this);
        }

    private:
        std::shared_ptr<std::vector<StubResponseSpec>> _queue;
        std::shared_ptr<std::atomic<int>> _liveCount;
    };

    auto queue = std::make_shared<std::vector<StubResponseSpec>>();
    auto live_stub_qnams = std::make_shared<std::atomic<int>>(0);
    AutoUpdater updater;
    updater.setCurrentVersion(QStringLiteral("1.0.0"));
    updater.setTransferTimeoutMs(80);
    updater.setNetworkAccessManagerFactory([queue, live_stub_qnams](QObject* parent) {
        return std::make_unique<StubQnam>(queue, live_stub_qnams, parent);
    });

    const QUrl api_url(QString::fromLatin1(AutoUpdater::kDefaultReleaseApiUrl), QUrl::StrictMode);

    // 1. Valid 200 JSON payload streamed in two chunks -> updateAvailable.
    {
        StubResponseSpec spec;
        spec.http_status = 200;
        spec.chunks = {
            QByteArrayLiteral("{\"tag_name\":\"v1.5.0\",\"name\":\"VChar64 1.5\","),
            QByteArrayLiteral("\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v1.5.0\",\"body\":\"Notes\"}"),
        };
        queue->push_back(std::move(spec));

        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(available_spy.count(), 1);
        QCOMPARE(available_spy.at(0).at(0).value<UpdateInfo>().version, QStringLiteral("1.5.0"));
    }

    // 2. Streaming payload exceeding 256 KiB aborts inside NetworkWorker -> checkFailed.
    {
        StubResponseSpec spec;
        spec.http_status = 200;
        spec.chunks = {
            QByteArray(128 * 1024, 'A'),
            QByteArray(128 * 1024, 'B'),
            QByteArray(1, 'C'),
        };
        queue->push_back(std::move(spec));

        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(failed_spy.count(), 1);
        QVERIFY(failed_spy.at(0).at(0).toString().contains(QStringLiteral("256 KiB")));
    }

    // 3. HTTP 404 (no published releases yet) -> upToDate.
    {
        StubResponseSpec spec;
        spec.http_status = 404;
        spec.error = QNetworkReply::ContentNotFoundError;
        spec.error_string = QStringLiteral("Not Found");
        queue->push_back(std::move(spec));

        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(up_to_date_spy.count(), 1);
    }

    // 4. HTTP 429 and HTTP 403 with X-RateLimit-Remaining: 0 -> rate-limit checkFailed.
    for (const int status : { 429, 403 }) {
        StubResponseSpec spec;
        spec.http_status = status;
        spec.error = QNetworkReply::ContentAccessDenied;
        spec.error_string = QStringLiteral("Rate limited");
        if (status == 403) {
            spec.headers.emplace_back("X-RateLimit-Remaining", "0");
        }
        queue->push_back(std::move(spec));

        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(failed_spy.count(), 1);
        QVERIFY(failed_spy.at(0).at(0).toString().contains(QStringLiteral("rate limit"), Qt::CaseInsensitive));
    }

    // 5. Final URL downgraded to http:// -> non-HTTPS redirect checkFailed.
    {
        StubResponseSpec spec;
        spec.http_status = 200;
        spec.final_url = QUrl(QStringLiteral("http://insecure.example.com/latest"));
        spec.chunks = { QByteArrayLiteral("{}") };
        queue->push_back(std::move(spec));

        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(failed_spy.count(), 1);
        QVERIFY(failed_spy.at(0).at(0).toString().contains(QStringLiteral("non-HTTPS")));
    }

    // 6. Stalled reply triggers NetworkWorker inactivity timeout -> checkFailed.
    {
        StubResponseSpec spec;
        spec.http_status = 200;
        spec.hang_without_finish = true;
        queue->push_back(std::move(spec));

        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(failed_spy.count(), 1);
        QVERIFY(failed_spy.at(0).at(0).toString().contains(QStringLiteral("timed out")));
    }

    // 7. Clearing the custom QNAM factory destroys the stale StubQnam and restores
    //    the default QNetworkAccessManager; a factory returning nullptr falls back
    //    safely instead of dereferencing null.
    {
        QCOMPARE(live_stub_qnams->load(std::memory_order_relaxed), 1);
        const QUrl unreachable_local_url(QStringLiteral("https://127.0.0.1:1/unreachable"), QUrl::StrictMode);

        updater.setNetworkAccessManagerFactory(nullptr);
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(unreachable_local_url);
        QVERIFY(finished_spy.wait(2000));
        QCOMPARE(failed_spy.count(), 1);
        QCOMPARE(live_stub_qnams->load(std::memory_order_relaxed), 0);

        updater.setNetworkAccessManagerFactory([](QObject*) -> std::unique_ptr<QNetworkAccessManager> {
            return nullptr;
        });
        QSignalSpy null_failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy null_finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(unreachable_local_url);
        QVERIFY(null_finished_spy.wait(2000));
        QCOMPARE(null_failed_spy.count(), 1);
    }
}

void TestClipboardAndNetwork::testWave3ClipboardPreviewAndAutoUpdater()
{
    // 1. #22: ClipboardCodec allows valid 2D selections spanning a partial final
    //    row in TILES and Bitmap CHARS payloads while rejecting rows starting >= max_range_entries.
    {
        ClipboardPayload tiles_ragged;
        tiles_ragged.type = State::CopyRange::TILES;
        tiles_ragged.offset = 0;
        tiles_ragged.blockSize = 4;
        tiles_ragged.skip = 12; // 16-col grid
        tiles_ragged.count = 2; // row 0: 0..3, row 1: starts at 16 (< 17), ragged tail 17..19 clipped on paste
        tiles_ragged.sourceRowWidth = 16;
        tiles_ragged.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 17 };
        tiles_ragged.charset = State::makeDefaultCharsetBuffer();
        tiles_ragged.tileColors.assign(17U, State::TILE_COLORS_DEFAULT);
        tiles_ragged.tileTable.assign(17U, uint16_t { 5U });

        const QByteArray wire_tiles = ClipboardCodec::serialize(tiles_ragged);
        const vchar64::Result<ClipboardPayload> decoded_tiles = ClipboardCodec::deserialize(wire_tiles);
        QVERIFY2(decoded_tiles.isOk(), qPrintable(decoded_tiles.isOk() ? QString() : decoded_tiles.error().detail));
        QCOMPARE(decoded_tiles.value().count, 2);
        QCOMPARE(decoded_tiles.value().blockSize, 4);

        // Bitmap CHARS: 1000 chars in 32-col grid (row 31 has 8 chars 992..999).
        ClipboardPayload chars_ragged;
        chars_ragged.type = State::CopyRange::CHARS;
        chars_ragged.offset = 30 * 32 + 6; // 966
        chars_ragged.blockSize = 4;
        chars_ragged.skip = 28; // row 1 starts at 998 (< 1000)
        chars_ragged.count = 2;
        chars_ragged.sourceRowWidth = 32;
        chars_ragged.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        chars_ragged.charset = State::makeDefaultCharsetBuffer(1000);
        chars_ragged.tileColors.assign(1000U, State::TILE_COLORS_DEFAULT);
        const QByteArray wire_chars = ClipboardCodec::serialize(chars_ragged);
        const vchar64::Result<ClipboardPayload> decoded_chars = ClipboardCodec::deserialize(wire_chars);
        QVERIFY2(decoded_chars.isOk(), qPrintable(decoded_chars.isOk() ? QString() : decoded_chars.error().detail));

        // Reject when last row starts at or beyond declared entry count (offset 998 + 32 = 1030 >= 1000).
        ClipboardPayload chars_oob = chars_ragged;
        chars_oob.offset = 998;
        const QByteArray wire_oob = ClipboardCodec::serialize(chars_oob);
        const vchar64::Result<ClipboardPayload> decoded_oob = ClipboardCodec::deserialize(wire_oob);
        QVERIFY(!decoded_oob.isOk());
        QCOMPARE(decoded_oob.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2. #44: buildC64PreviewColorRam() single-pass char->first-tile LUT in Arbitrary PER_TILE mode.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        std::vector<uint16_t> table(300U * 4U, uint16_t { 0U });
        // Tile 2 uses char 42, tile 10 also uses char 42 -> char 42 must take tile 2's color (first owner).
        table[2U * 4U + 1U] = 42U;
        table[10U * 4U + 0U] = 42U;
        // Tile 280 uses char 99 -> char 99 takes tile 280's color.
        table[280U * 4U + 3U] = 99U;
        QVERIFY(state.setTileTableDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 },
            table));
        state.setTileColorDirect(0, 1U);
        state.setTileColorDirect(2, 5U);
        state.setTileColorDirect(10, 7U);
        state.setTileColorDirect(280, 14U);

        const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(state);
        const auto screen_offset_for_char = [](int ch) -> size_t {
            return static_cast<size_t>((ch / 32) * 40 + (ch % 32));
        };
        QCOMPARE(color_ram[screen_offset_for_char(42)], uint8_t { 5U });
        QCOMPARE(color_ram[screen_offset_for_char(99)], uint8_t { 14U });
        QCOMPARE(color_ram[screen_offset_for_char(77)], uint8_t { 0x08U }); // unreferenced char keeps default
    }

    // 3. #45: AutoUpdater treats a matching stable release (v1.2.0) as newer than a
    //    current pre-release build (1.2.0-rc.1).
    {
        AutoUpdater updater;
        updater.setCurrentVersion(QStringLiteral("1.2.0-rc.1"));
        QSignalSpy available_spy(&updater, &AutoUpdater::updateAvailable);
        QSignalSpy up_to_date_spy(&updater, &AutoUpdater::upToDate);
        const QByteArray stable_json = QByteArrayLiteral(
            "{\"tag_name\":\"v1.2.0\",\"name\":\"VChar64 v1.2.0\","
            "\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0\","
            "\"body\":\"Stable release\",\"draft\":false,\"prerelease\":false}");
        updater.processReleasePayload(stable_json);
        QCOMPARE(available_spy.count(), 1);
        QCOMPARE(up_to_date_spy.count(), 0);

        // Stable 1.2.0 against remote v1.2.0 remains up-to-date.
        AutoUpdater stable_updater;
        stable_updater.setCurrentVersion(QStringLiteral("1.2.0"));
        QSignalSpy stable_avail_spy(&stable_updater, &AutoUpdater::updateAvailable);
        QSignalSpy stable_uptodate_spy(&stable_updater, &AutoUpdater::upToDate);
        stable_updater.processReleasePayload(stable_json);
        QCOMPARE(stable_avail_spy.count(), 0);
        QCOMPARE(stable_uptodate_spy.count(), 1);
    }
}

void TestClipboardAndNetwork::testWave4AutoUpdaterTimeoutAndSanitizerLinearSpeed()
{
    // 1. [067] NetworkWorker classifies QNetworkReply::TimeoutError and
    //    QNetworkReply::OperationCanceledError as kTimedOut.
    class ImmediateErrorReply final : public QNetworkReply {
    public:
        ImmediateErrorReply(
            const QNetworkRequest& req,
            QNetworkReply::NetworkError error_code,
            const QString& error_text,
            QObject* parent)
            : QNetworkReply(parent)
        {
            setRequest(req);
            setUrl(req.url());
            setOperation(QNetworkAccessManager::GetOperation);
            setError(error_code, error_text);
            open(QIODevice::ReadOnly);
            QMetaObject::invokeMethod(
                this,
                [this]() { emit finished(); },
                Qt::QueuedConnection);
        }

        void abort() override { }

    protected:
        qint64 readData(char*, qint64) override { return -1; }
    };

    class ImmediateErrorQnam final : public QNetworkAccessManager {
    public:
        ImmediateErrorQnam(QNetworkReply::NetworkError error_code, QString error_text, QObject* parent)
            : QNetworkAccessManager(parent)
            , _errorCode(error_code)
            , _errorText(std::move(error_text))
        {
        }

    protected:
        QNetworkReply* createRequest(Operation, const QNetworkRequest& req, QIODevice*) override
        {
            return new ImmediateErrorReply(req, _errorCode, _errorText, this);
        }

    private:
        QNetworkReply::NetworkError _errorCode;
        QString _errorText;
    };

    const QUrl api_url(QString::fromLatin1(AutoUpdater::kDefaultReleaseApiUrl), QUrl::StrictMode);
    for (const QNetworkReply::NetworkError err_code : {
             QNetworkReply::TimeoutError,
             QNetworkReply::OperationCanceledError }) {
        AutoUpdater updater;
        updater.setTransferTimeoutMs(250);
        updater.setNetworkAccessManagerFactory([err_code](QObject* parent) {
            return std::make_unique<ImmediateErrorQnam>(err_code, QStringLiteral("Simulated transfer timeout"), parent);
        });
        QSignalSpy failed_spy(&updater, &AutoUpdater::checkFailed);
        QSignalSpy finished_spy(&updater, &AutoUpdater::updateCheckFinished);
        updater.checkUpdate(api_url);
        QTRY_COMPARE_WITH_TIMEOUT(finished_spy.count(), 1, 5000);
        QCOMPARE(failed_spy.count(), 1);
        const QString reason = failed_spy.at(0).at(0).toString();
        QVERIFY2(reason.contains(QStringLiteral("timed out"), Qt::CaseInsensitive), qPrintable(reason));
    }

    // 2. [111] sanitizeReleaseNotesToPlainText() runs in strict linear O(N) time
    //    on 256 KiB adversarial inputs without regex backtracking, and fails closed
    //    on unclosed <script> blocks.
    {
        const QString unclosed_script = QStringLiteral("Safe line<script>alert('pwned')");
        const QString sanitized_unclosed = AutoUpdater::sanitizeReleaseNotesToPlainText(unclosed_script);
        QCOMPARE(sanitized_unclosed, QStringLiteral("Safe line"));
        QVERIFY(!sanitized_unclosed.contains(QStringLiteral("alert"), Qt::CaseInsensitive));

        QString adversarial;
        adversarial.reserve(262144);
        adversarial.append(QString(65536, QLatin1Char('[')));
        adversarial.append(QStringLiteral("]"));
        adversarial.append(QString(65536, QLatin1Char('*')));
        adversarial.append(QString(65536, QLatin1Char('`')));
        adversarial.append(QString(65536, QLatin1Char('<')));

        QElapsedTimer timer;
        timer.start();
        const QString cleaned = AutoUpdater::sanitizeReleaseNotesToPlainText(adversarial);
        const qint64 elapsed_ms = timer.elapsed();
        QVERIFY(!cleaned.isEmpty());
        QVERIFY2(
            elapsed_ms < 1000,
            qPrintable(QStringLiteral("Adversarial 256 KiB release notes took %1 ms").arg(elapsed_ms)));
    }
}

void TestClipboardAndNetwork::testAuditWave6AutoUpdaterVersionCompareAndPreviewAbort()
{
    // 1. [#11] AutoUpdater compares normalized version segments via QVersionNumber::compare()
    //    so a 2-segment pre-release (`1.2-rc1`) upgrades to a 3-segment stable tag (`v1.2.0`)
    //    and vice versa, while equal stable versions (`1.2` vs `v1.2.0`) report up-to-date.
    {
        const QByteArray stable_3seg_json = QByteArrayLiteral(
            "{\"tag_name\":\"v1.2.0\",\"name\":\"VChar64 v1.2.0\","
            "\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v1.2.0\","
            "\"body\":\"Stable release\",\"draft\":false,\"prerelease\":false}");
        const QByteArray stable_2seg_json = QByteArrayLiteral(
            "{\"tag_name\":\"v1.2\",\"name\":\"VChar64 v1.2\","
            "\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v1.2\","
            "\"body\":\"Stable release\",\"draft\":false,\"prerelease\":false}");

        AutoUpdater updater_2to3;
        updater_2to3.setCurrentVersion(QStringLiteral("1.2-rc1"));
        QSignalSpy avail_2to3(&updater_2to3, &AutoUpdater::updateAvailable);
        QSignalSpy uptodate_2to3(&updater_2to3, &AutoUpdater::upToDate);
        updater_2to3.processReleasePayload(stable_3seg_json);
        QCOMPARE(avail_2to3.count(), 1);
        QCOMPARE(uptodate_2to3.count(), 0);

        AutoUpdater updater_3to2;
        updater_3to2.setCurrentVersion(QStringLiteral("1.2.0-rc1"));
        QSignalSpy avail_3to2(&updater_3to2, &AutoUpdater::updateAvailable);
        QSignalSpy uptodate_3to2(&updater_3to2, &AutoUpdater::upToDate);
        updater_3to2.processReleasePayload(stable_2seg_json);
        QCOMPARE(avail_3to2.count(), 1);
        QCOMPARE(uptodate_3to2.count(), 0);

        AutoUpdater updater_equal_stable;
        updater_equal_stable.setCurrentVersion(QStringLiteral("1.2"));
        QSignalSpy avail_eq(&updater_equal_stable, &AutoUpdater::updateAvailable);
        QSignalSpy uptodate_eq(&updater_equal_stable, &AutoUpdater::upToDate);
        updater_equal_stable.processReleasePayload(stable_3seg_json);
        QCOMPARE(avail_eq.count(), 0);
        QCOMPARE(uptodate_eq.count(), 1);
    }

    // 2. [#12] ServerPreview::disconnectPreview() with unsent buffered bytes aborts
    //    immediately instead of hanging in ClosingState, emitting previewDisconnected()
    //    exactly once.
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        State state;
        ServerPreview preview;
        preview.setActiveState(&state);
        QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
        QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);

        preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
        QTRY_VERIFY(server.hasPendingConnections());
        std::unique_ptr<QTcpSocket> peer_socket(server.nextPendingConnection());
        QVERIFY(peer_socket != nullptr);
        // Never read from `peer_socket` so the peer behaves like a hung C64.
        peer_socket->setReadBufferSize(1);
        QTRY_COMPARE(connected_spy.count(), 1);
        QVERIFY(preview.isConnected());

        // Trigger a full sync (which writes immediately to the client socket while the
        // peer stops reading) and immediately disconnect.
        preview.requestFullSync();
        preview.disconnectPreview();

        QVERIFY(!preview.isConnected());
        QVERIFY(!preview.isConnecting());
        QCOMPARE(disconnected_spy.count(), 1);
        QCoreApplication::processEvents();
        QCOMPARE(disconnected_spy.count(), 1);
    }
}

void TestClipboardAndNetwork::testPonytailAuditAutoUpdaterDomainPinningAndUserInfoRejection()
{
    // #12: isStrictHttpsUrl rejects userInfo (`github.com@evil.example`), and
    // processReleasePayload rejects non-GitHub hosts or path-traversal URLs.
    QVERIFY(!AutoUpdater::isStrictHttpsUrl(QUrl(QStringLiteral("https://github.com@evil.example/vchar64.dmg"))));
    QVERIFY(AutoUpdater::isStrictHttpsUrl(QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/releases/tag/v2.0.0"))));

    AutoUpdater updater;
    updater.setCurrentVersion(QStringLiteral("1.0.0"));
    QSignalSpy update_available_spy(&updater, &AutoUpdater::updateAvailable);
    QSignalSpy check_failed_spy(&updater, &AutoUpdater::checkFailed);

    const std::array<QByteArray, 4> rejected_urls = {
        QByteArrayLiteral("https://github.com@evil.example/ricardoquesada/vchar64/releases/tag/v2.0.0"),
        QByteArrayLiteral("https://evil.example/ricardoquesada/vchar64/releases/tag/v2.0.0"),
        QByteArrayLiteral("https://github.com/otheruser/vchar64/releases/tag/v2.0.0"),
        QByteArrayLiteral("https://github.com/ricardoquesada/vchar64/../../evil/releases/tag/v2.0.0"),
    };
    for (const QByteArray& bad_url : rejected_urls) {
        update_available_spy.clear();
        check_failed_spy.clear();
        const QByteArray payload = QByteArrayLiteral("{\"tag_name\":\"v2.0.0\",\"html_url\":\"")
            + bad_url
            + QByteArrayLiteral("\",\"body\":\"Notes\"}");
        updater.processReleasePayload(payload);
        QCOMPARE(update_available_spy.count(), 0);
        QCOMPARE(check_failed_spy.count(), 1);
    }

    update_available_spy.clear();
    check_failed_spy.clear();
    updater.processReleasePayload(QByteArrayLiteral(
        "{\"tag_name\":\"v2.0.0\",\"html_url\":\"https://github.com/ricardoquesada/vchar64/releases/tag/v2.0.0\",\"body\":\"Notes\"}"));
    QCOMPARE(update_available_spy.count(), 1);
    QCOMPARE(check_failed_spy.count(), 0);
}

void TestClipboardAndNetwork::testClipboardCodecCrossModeBitmapTextCopyPaste()
{
    State state(QString(), QSize(6, 4));

    // Bank 0: Bitmap Multicolor, PER_CHAR, 1x1 Formulaic, 600 chars (Map 0).
    const State::CharsetBuffer bank0_cs = State::makeDefaultCharsetBuffer(600);
    State::MapBuffer map0(24U, uint16_t { 0U });
    State::ColorMapBuffer color0(24U, uint8_t { 0x05U });
    State::ScreenColorMapBuffer screen0(24U, uint8_t { 0x42U });
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 3; ++col) {
            const size_t idx = static_cast<size_t>(row * 6 + col);
            map0[idx] = static_cast<uint16_t>(300 + row * 3 + col);
            color0[idx] = static_cast<uint8_t>((3 + row * 3 + col) & 0x0F);
            screen0[idx] = static_cast<uint8_t>(0x60 + row * 3 + col);
        }
    }
    QVERIFY(state.assignImportedBuffers(
        bank0_cs,
        State::makeDefaultTileColorsBuffer(600),
        QSize(6, 4),
        { map0 },
        { color0 },
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
        { },
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::makeDefaultTileScreenColorsBuffer(600),
        { screen0 }));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 0x0BU);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 0x07U);

    // Bank 1: Text Multicolor, GLOBAL, 2x2 Arbitrary, 120 metatiles (Map 1).
    const int bank1 = state.addCharsetBank(
        QStringLiteral("TextLevel"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    State::MapBuffer map1(24U, uint16_t { 12U });
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 3; ++col) {
            map1[static_cast<size_t>(row * 6 + col)] = static_cast<uint16_t>(20 + row * 3 + col);
        }
    }
    state.addImportedMap(QSize(6, 4), map1, { }, { }, QStringLiteral("Map1"), bank1);
    state.clearUndoStack();

    // 1. ClipboardCodec::fromStateSelection reads map-bank mode even while inspecting an incompatible bank!
    state.setMapIndex(0);
    state.setActiveBankIndex(bank1); // Inspect Text GLOBAL Bank 1 while copying from Bitmap PER_CHAR Map 0!
    State::CopyRange copy_range { };
    copy_range.type = State::CopyRange::MAP;
    copy_range.offset = 0;
    copy_range.blockSize = 3;
    copy_range.skip = 3;
    copy_range.count = 2;
    const ClipboardPayload bmp_payload = ClipboardCodec::fromStateSelection(state, copy_range);
    QCOMPARE(bmp_payload.mapCells.size(), size_t { 6U });
    QCOMPARE(bmp_payload.mapCells[0], uint16_t { 300U });
    QCOMPARE(bmp_payload.mapCells[5], uint16_t { 305U });
    QCOMPARE(bmp_payload.mapColors.size(), size_t { 6U });
    QCOMPARE(bmp_payload.mapScreenColors.size(), size_t { 6U });
    QCOMPARE(bmp_payload.mapScreenColors[0], uint8_t { 0x60U });

    // 2. Bitmap -> Text paste: clamps tile indices 300..305 to 119, ignores screenColors, keeps screenColorMap empty.
    state.setMapIndex(1);
    const State::MapBuffer map1_before = state.mapAt(1);
    state.paste(0, bmp_payload);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 3; ++col) {
            QCOMPARE(state.getTileIndexFromMap(1, QPoint(col, row)), 119);
        }
    }
    QCOMPARE(state.screenColorMapAt(1), nullptr);
    state.undo();
    QCOMPARE(state.mapAt(1), map1_before);
    QCOMPARE(state.screenColorMapAt(1), nullptr);

    // 3. Text -> Bitmap paste: fills target screenColorCells with Bank 0's default packed screen color (0xB7), undo restores 0x42.
    state.setMapIndex(1);
    state.setActiveBankIndex(0); // Inspect Bitmap PER_CHAR Bank 0 while copying from Text GLOBAL Map 1!
    const ClipboardPayload text_payload = ClipboardCodec::fromStateSelection(state, copy_range);
    QCOMPARE(text_payload.mapCells.size(), size_t { 6U });
    QCOMPARE(text_payload.mapCells[0], uint16_t { 20U });
    QVERIFY(text_payload.mapColors.empty());
    QVERIFY(text_payload.mapScreenColors.empty());

    state.setMapIndex(0);
    const uint8_t expected_default_screen = State::packScreenColor(0x0B, 0x07); // 0xB7
    state.paste(3, text_payload); // Paste into top-right 3x2 (x=3..5, y=0..1)
    for (int row = 0; row < 2; ++row) {
        for (int col = 3; col < 6; ++col) {
            QCOMPARE(state.getTileIndexFromMap(0, QPoint(col, row)), 20 + row * 3 + (col - 3));
            QCOMPARE(state.getScreenColorFromMap(0, QPoint(col, row)), static_cast<int>(expected_default_screen));
        }
    }
    state.undo();
    for (int row = 0; row < 2; ++row) {
        for (int col = 3; col < 6; ++col) {
            QCOMPARE(state.getTileIndexFromMap(0, QPoint(col, row)), 0);
            QCOMPARE(state.getScreenColorFromMap(0, QPoint(col, row)), 0x42);
        }
    }

    // 4. Text -> Bitmap Hi-Res paste: uses PEN_MULTICOLOR1 (ink) / PEN_MULTICOLOR2 (paper),
    //    never hidden PEN_FOREGROUND / PEN_BACKGROUND.
    const State::CharsetBuffer bank2_cs = State::makeDefaultCharsetBuffer(600);
    const int bank2 = state.addCharsetBank(
        QStringLiteral("HiResBmp"),
        -1,
        &bank2_cs,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_HIRES,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    const State::MapBuffer map2(24U, uint16_t { 0U });
    const State::ColorMapBuffer color2(24U, uint8_t { 0x05U });
    const State::ScreenColorMapBuffer screen2(24U, uint8_t { 0x93U });
    state.addImportedMap(QSize(6, 4), map2, color2, screen2, QStringLiteral("Map2"), bank2);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, 0x01U); // Ink = White
    state.setPenColorDirect(State::PEN_MULTICOLOR2, 0x06U); // Paper = Blue
    state.setPenColorDirect(State::PEN_FOREGROUND, 0x0EU); // Hidden in Bitmap Hi-Res
    state.setPenColorDirect(State::PEN_BACKGROUND, 0x00U); // Hidden in Bitmap Hi-Res
    state.clearUndoStack();

    state.setMapIndex(2);
    const uint8_t expected_hires_screen = State::packScreenColor(0x01U, 0x06U); // 0x16, NOT 0xE0
    state.paste(3, text_payload);
    for (int row = 0; row < 2; ++row) {
        for (int col = 3; col < 6; ++col) {
            QCOMPARE(state.getTileIndexFromMap(2, QPoint(col, row)), 20 + row * 3 + (col - 3));
            QCOMPARE(state.getScreenColorFromMap(2, QPoint(col, row)), static_cast<int>(expected_hires_screen));
        }
    }
    state.undo();
    for (int row = 0; row < 2; ++row) {
        for (int col = 3; col < 6; ++col) {
            QCOMPARE(state.getTileIndexFromMap(2, QPoint(col, row)), 0);
            QCOMPARE(state.getScreenColorFromMap(2, QPoint(col, row)), 0x93);
        }
    }
}

void TestClipboardAndNetwork::testServerPreviewPerBankBitmapTextPauseResumeAndSameModeNoResync()
{
    QTcpServer server;
    QVERIFY2(server.listen(QHostAddress::LocalHost, 0), qPrintable(server.errorString()));

    // 3-bank project: Bank 0 (Bitmap MC, Map 0), Bank 1 (Text MC, Map 1), Bank 2 (Text MC, Map 2).
    State state(QString(), QSize(4, 2));
    state.setCharacterModeDirect(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.mapAdd();
    const int bank1_text_mc = state.addCharsetBank(
        QStringLiteral("TextMC1"),
        -1,
        nullptr,
        1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank1_text_mc, 1);
    state.mapAdd();
    const int bank2_text_mc = state.addCharsetBank(
        QStringLiteral("TextMC2"),
        -1,
        nullptr,
        2,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank2_text_mc, 2);

    // Start on Map 0 (Bitmap Multicolor, Bank 0).
    state.setMapIndex(0);
    QCOMPARE(state.activeBankIndex(), 0);
    QVERIFY(state.isBitmapMulticolorMode());

    ServerPreview preview;
    preview.setActiveState(&state);
    QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
    preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
    QTRY_VERIFY(connected_spy.count() == 1 && server.hasPendingConnections());

    QTcpSocket* const server_socket = server.nextPendingConnection();
    QVERIFY(server_socket != nullptr);
    MockContikiPreviewServer contiki(server_socket, /*auto_pong=*/true, &server);

    // 1. Zero packets transmitted on Bitmap Map 0 even after tile/pen edits.
    state.tilePaint(0, QPoint(0, 0), State::PEN_FOREGROUND);
    state.setColorForPen(State::PEN_BACKGROUND, 6);
    QCoreApplication::processEvents();
    QCOMPARE(contiki.packets().size(), size_t { 0U });
    QCOMPARE(preview.queuedBytes(), size_t { 0U });

    // 2. Switching to Map 1 (Text MC) fires characterModeChanged -> automatic full sync!
    state.setMapIndex(1);
    QCOMPARE(state.activeBankIndex(), bank1_text_mc);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));

    // 3. Switching Map 1 (Text MC) -> Map 2 (Text MC, same mode & identical zeroed buffers)
    //    must NOT emit characterModeChanged or spam redundant $D011/$D016/TYPE_FILL packets.
    contiki.ClearRecordedPackets();
    QSignalSpy mode_spy(&state, &State::characterModeChanged);
    state.setMapIndex(2);
    QCOMPARE(state.activeBankIndex(), bank2_text_mc);
    QTRY_VERIFY(!preview.isAwaitingPong() && preview.queuedBytes() == 0U);
    QCoreApplication::processEvents();
    QCOMPARE(mode_spy.count(), 0);
    QCOMPARE(contiki.packets().size(), size_t { 0U });
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U));
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U));
    QVERIFY(!contiki.HasPacket(static_cast<uint8_t>(TYPE_FILL), 0xD800U));

    // 4. Switching back to Map 0 (Bitmap MC) pauses wire traffic again.
    contiki.ClearRecordedPackets();
    state.setMapIndex(0);
    QCOMPARE(state.activeBankIndex(), 0);
    state.tilePaint(1, QPoint(2, 2), State::PEN_MULTICOLOR1);
    QCoreApplication::processEvents();
    QCOMPARE(contiki.packets().size(), size_t { 0U });
    QCOMPARE(preview.queuedBytes(), size_t { 0U });

    // 5. Switching back to Map 1 (Text MC) resumes full sync cleanly.
    state.setMapIndex(1);
    QTRY_VERIFY(
        !preview.isAwaitingPong()
        && preview.queuedBytes() == 0U
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD011U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD016U)
        && contiki.HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
    QVERIFY2(contiki.parse_error().isEmpty(), qPrintable(contiki.parse_error()));

    preview.disconnectPreview();
}

void TestClipboardAndNetwork::testWave3AServerPreviewSocketErrorWriteFailSingletonAndDedup()
{
    // 1. P1-7: onSocketError detaches and aborts _socket BEFORE emitting
    //    previewError so slots observe !isConnected() && !isConnecting(),
    //    emits previewDisconnected once when previously connected, and allows
    //    re-entrant connectPreview().
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));

        bool observed_connected = true;
        bool observed_connecting = true;
        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QObject::connect(
            &harness.preview,
            &ServerPreview::previewError,
            &harness.preview,
            [&](const QString&) {
                observed_connected = harness.preview.isConnected();
                observed_connecting = harness.preview.isConnecting();
            });

        // Remote peer closes cleanly -> Qt emits RemoteHostClosedError while connected.
        harness.server_socket->close();
        QTRY_COMPARE(error_spy.count(), 1);
        QVERIFY(!observed_connected);
        QVERIFY(!observed_connecting);
        QCOMPARE(disconnected_spy.count(), 1);
        QVERIFY(!harness.preview.isConnected());
        QVERIFY(!harness.preview.isConnecting());
    }
    {
        State state;
        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));

        QTcpServer reconnect_server;
        QVERIFY(reconnect_server.listen(QHostAddress::LocalHost, 0));

        bool observed_connected = true;
        bool observed_connecting = true;
        bool reconnected = false;
        QSignalSpy error_spy(&harness.preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&harness.preview, &ServerPreview::previewDisconnected);
        QObject::connect(
            &harness.preview,
            &ServerPreview::previewError,
            &harness.preview,
            [&](const QString&) {
                observed_connected = harness.preview.isConnected();
                observed_connecting = harness.preview.isConnecting();
                if (!reconnected) {
                    reconnected = true;
                    harness.preview.connectPreview(
                        QStringLiteral("127.0.0.1"),
                        reconnect_server.serverPort());
                }
            });

        QVERIFY(QMetaObject::invokeMethod(
            &harness.preview,
            "onSocketError",
            Qt::DirectConnection,
            Q_ARG(QAbstractSocket::SocketError, QAbstractSocket::NetworkError)));
        QCOMPARE(error_spy.count(), 1);
        QVERIFY(!observed_connected);
        QVERIFY(!observed_connecting);
        QCOMPARE(disconnected_spy.count(), 0);
        QTRY_VERIFY(harness.preview.isConnected());
        harness.preview.disconnectPreview();
    }

    // 2. P2-24: writeRawToSocket() failure (return -1, short write, PING write
    //    failure, and synchronous errorOccurred inside writeData) unwinds
    //    safely without crashing, double-aborting, or arming _pongTimer.
    class FailingWriteTcpSocket final : public QTcpSocket {
    public:
        enum class FailureMode {
            kReturnError,
            kShortWrite,
            kEmitErrorAndFail,
        };

        FailingWriteTcpSocket(
            int fail_on_call,
            FailureMode mode,
            std::shared_ptr<int> write_calls)
            : _failOnCall(fail_on_call)
            , _mode(mode)
            , _writeCalls(std::move(write_calls))
        {
        }

    protected:
        qint64 writeData(const char* data, qint64 max_size) override
        {
            const int call_number = _writeCalls ? (++(*_writeCalls)) : 1;
            if (call_number == _failOnCall) {
                setErrorString(QStringLiteral("Simulated socket write failure"));
                if (_mode == FailureMode::kShortWrite) {
                    return (max_size > 1) ? (max_size - 1) : qint64 { 0 };
                }
                if (_mode == FailureMode::kEmitErrorAndFail) {
                    emit errorOccurred(QAbstractSocket::NetworkError);
                }
                return -1;
            }
            return QTcpSocket::writeData(data, max_size);
        }

    private:
        int _failOnCall = 1;
        FailureMode _mode = FailureMode::kReturnError;
        std::shared_ptr<int> _writeCalls;
    };

    // 2a. Failure on call #1 (first packet in drainTxQueue while more packets remain queued)
    //     for both return -1 and partial/short write.
    for (const FailingWriteTcpSocket::FailureMode mode : {
             FailingWriteTcpSocket::FailureMode::kReturnError,
             FailingWriteTcpSocket::FailureMode::kShortWrite,
         }) {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        State state;
        ServerPreview preview;
        preview.setActiveState(&state);
        auto write_calls = std::make_shared<int>(0);
        preview.setSocketFactory([mode, write_calls]() {
            return std::make_unique<FailingWriteTcpSocket>(1, mode, write_calls);
        });

        QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);

        preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
        QTRY_COMPARE(error_spy.count(), 1);
        QCOMPARE(connected_spy.count(), 1);
        QCOMPARE(disconnected_spy.count(), 1);
        QCOMPARE(*write_calls, 1);
        QVERIFY(!preview.isConnected());
        QVERIFY(!preview.isConnecting());
        QCOMPARE(preview.queuedBytes(), size_t { 0U });
        QVERIFY(error_spy.at(0).at(0).toString().contains(QStringLiteral("Simulated socket write failure")));
    }

    // 2b. Failure on call #2 (TYPE_PING inside sendPingBarrier): aborts once
    //     and never starts _pongTimer.
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        State state;
        ServerPreview preview;
        preview.setActiveState(&state);
        preview.setPongTimeoutMs(40);
        auto write_calls = std::make_shared<int>(0);
        preview.setSocketFactory([write_calls]() {
            return std::make_unique<FailingWriteTcpSocket>(
                2,
                FailingWriteTcpSocket::FailureMode::kReturnError,
                write_calls);
        });

        QSignalSpy connected_spy(&preview, &ServerPreview::previewConnected);
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);

        preview.connectPreview(QStringLiteral("127.0.0.1"), server.serverPort());
        QTRY_COMPARE(error_spy.count(), 1);
        QCOMPARE(connected_spy.count(), 1);
        QCOMPARE(disconnected_spy.count(), 1);
        QCOMPARE(*write_calls, 2);
        QVERIFY(!preview.isConnected());
        QVERIFY(!preview.isAwaitingPong());
        QCOMPARE(preview.queuedBytes(), size_t { 0U });

        // Wait past the 40 ms PONG timeout to confirm _pongTimer was not armed.
        QTest::qWait(100);
        QCOMPARE(error_spy.count(), 1);
        QCOMPARE(disconnected_spy.count(), 1);
    }

    // 2c. Synchronous errorOccurred inside writeData() + re-entrant connectPreview()
    //     must emit previewError once and keep the replacement socket alive.
    {
        QTcpServer server1;
        QVERIFY(server1.listen(QHostAddress::LocalHost, 0));
        QTcpServer server2;
        QVERIFY(server2.listen(QHostAddress::LocalHost, 0));

        State state;
        ServerPreview preview;
        preview.setActiveState(&state);
        auto write_calls = std::make_shared<int>(0);
        preview.setSocketFactory([write_calls]() {
            return std::make_unique<FailingWriteTcpSocket>(
                1,
                FailingWriteTcpSocket::FailureMode::kEmitErrorAndFail,
                write_calls);
        });

        bool reconnected = false;
        QSignalSpy error_spy(&preview, &ServerPreview::previewError);
        QSignalSpy disconnected_spy(&preview, &ServerPreview::previewDisconnected);
        QObject::connect(&preview, &ServerPreview::previewError, &preview, [&](const QString&) {
            if (!reconnected) {
                reconnected = true;
                preview.setSocketFactory(nullptr);
                preview.connectPreview(QStringLiteral("127.0.0.1"), server2.serverPort());
            }
        });

        preview.connectPreview(QStringLiteral("127.0.0.1"), server1.serverPort());
        QTRY_VERIFY(reconnected && preview.isConnected());
        QCOMPARE(error_spy.count(), 1);
        QCOMPARE(disconnected_spy.count(), 0);
        preview.disconnectPreview();
    }

    // 3. P2-25: destroying a stack-allocated ServerPreview must NOT clear the
    //    singleton _instance pointer, while destroying _instance directly clears it.
    {
        ServerPreview::deleteInstance();
        ServerPreview* const singleton = ServerPreview::getInstance();
        QVERIFY(singleton != nullptr);
        QCOMPARE(ServerPreview::getInstance(), singleton);

        {
            ServerPreview stack_preview;
            QVERIFY(&stack_preview != singleton);
        }
        QCOMPARE(ServerPreview::getInstance(), singleton);

        delete singleton;
        ServerPreview* const recreated = ServerPreview::getInstance();
        QVERIFY(recreated != nullptr);
        QCOMPARE(ServerPreview::getInstance(), recreated);
        ServerPreview::deleteInstance();
    }

    // 4. P2-26: duplicate $A5E0 tile-screen transmissions and redundant full-sync
    //    packets during synchronous mode-switch cascades are deduplicated.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect(
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 100 }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        LoopbackPreviewHarness harness;
        QVERIFY(harness.ConnectWithState(&state));
        harness.contiki->ClearRecordedPackets();

        // Repeated tilePropertiesUpdated() / tileCompositionUpdated() and editing
        // tile 96 (outside the 96-tile 2x2 preview area) leave $A5E0 unchanged -> 0 packets.
        harness.preview.tilePropertiesUpdated();
        harness.preview.tileCompositionUpdated(0);
        state.setTileCharIndex(96, 0, 0, 7, false);
        harness.preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
        QVERIFY(!harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));

        // Mutating visible tile 0 changes $A5E0 -> emits exactly one $A5E0 packet.
        harness.contiki->ClearRecordedPackets();
        state.setTileCharIndex(0, 0, 0, 42, false);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));
        int a5e0_count = 0;
        for (const ParsedWirePacket& packet : harness.contiki->packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM) && packet.address_or_index == 0xA5E0U) {
                ++a5e0_count;
            }
        }
        QCOMPARE(a5e0_count, 1);

        // Bitmap -> Text synchronous cascade must transmit chunk 0, chunk 1, and
        // $A5E0 exactly once each despite trailing tilePropertiesUpdated / charsetUpdated signals.
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(harness.preview.queuedBytes(), size_t { 0U });
        harness.contiki->ClearRecordedPackets();

        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xA5E0U));

        int chunk0_count = 0;
        int chunk1_count = 0;
        int cascade_a5e0_count = 0;
        for (const ParsedWirePacket& packet : harness.contiki->packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)
                && packet.address_or_index == 0U
                && packet.count == 128U) {
                ++chunk0_count;
            } else if (packet.type == static_cast<uint8_t>(TYPE_SET_CHARS)
                && packet.address_or_index == 128U
                && packet.count == 128U) {
                ++chunk1_count;
            } else if (packet.type == static_cast<uint8_t>(TYPE_SET_MEM)
                && packet.address_or_index == 0xA5E0U) {
                ++cascade_a5e0_count;
            }
        }
        QCOMPARE(chunk0_count, 1);
        QCOMPARE(chunk1_count, 1);
        QCOMPARE(cascade_a5e0_count, 1);

        // Incremental bytesUpdated() invalidates the full-charset cache so
        // reverting byte 0 via charsetUpdated() is never suppressed.
        const uint8_t original_byte0 = state.getCharsetBuffer()[0];
        const uint8_t mutated_byte0 = static_cast<uint8_t>(original_byte0 ^ 0xFFU);
        state.setCharsetBytes(&mutated_byte0, 1U);
        harness.contiki->ClearRecordedPackets();
        harness.preview.bytesUpdated(0, 1);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U));

        harness.contiki->ClearRecordedPackets();
        state.setCharsetBytes(&original_byte0, 1U);
        harness.preview.charsetUpdated();
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_CHARS), 0U));

        // FOREGROUND_COLOR_GLOBAL deduplicates identical TYPE_FILL($D800) writes
        // while clearing the cache whenever non-GLOBAL Color RAM is transmitted.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_FOREGROUND, 3U);
        harness.contiki->ClearRecordedPackets();
        harness.preview.colorPropertiesUpdated(State::PEN_FOREGROUND);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_FILL), 0xD800U));

        harness.contiki->ClearRecordedPackets();
        harness.preview.tilePropertiesUpdated();
        harness.preview.colorPropertiesUpdated(State::PEN_FOREGROUND);
        harness.preview.colorPropertiesUpdated(State::PEN_BACKGROUND); // TCP ordering fence
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_POKE), 0xD021U));
        QVERIFY(!harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_FILL), 0xD800U));

        // Mutating global foreground color transmits exactly one TYPE_FILL($D800, 11, 1000).
        harness.contiki->ClearRecordedPackets();
        state.setPenColorDirect(State::PEN_FOREGROUND, 11U);
        harness.preview.colorPropertiesUpdated(State::PEN_FOREGROUND);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_FILL), 0xD800U));
        int global_fill_count = 0;
        for (const ParsedWirePacket& packet : harness.contiki->packets()) {
            if (packet.type == static_cast<uint8_t>(TYPE_FILL) && packet.address_or_index == 0xD800U) {
                ++global_fill_count;
                QCOMPARE(packet.value_or_token, uint8_t { 11U });
            }
        }
        QCOMPARE(global_fill_count, 1);

        // Writing PER_TILE Color RAM invalidates _lastSentGlobalFg so switching
        // back to GLOBAL with the same fg=11 transmits TYPE_FILL($D800) again.
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
        harness.contiki->ClearRecordedPackets();
        harness.preview.colorPropertiesUpdated(State::PEN_FOREGROUND);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_SET_MEM), 0xD800U));

        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        harness.contiki->ClearRecordedPackets();
        harness.preview.colorPropertiesUpdated(State::PEN_FOREGROUND);
        QTRY_VERIFY(
            !harness.preview.isAwaitingPong()
            && harness.preview.queuedBytes() == 0U
            && harness.contiki->HasPacket(static_cast<uint8_t>(TYPE_FILL), 0xD800U));

        harness.preview.disconnectPreview();
    }
}

void TestClipboardAndNetwork::testWave3AAutoUpdaterSanitizerUnclosedTagAndDelimiters()
{
    // 1. P2-27: unclosed `<script` / `<style` opening tags without `>` fail
    //    closed and truncate at the opening `<`.
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(
            QStringLiteral("Safe intro<script src=\"https://evil.example/x.js\"")),
        QStringLiteral("Safe intro"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(
            QStringLiteral("Safe intro<STYLE body{color:red")),
        QStringLiteral("Safe intro"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("<script")),
        QString());

    // 2. P2-28: paired double/triple delimiters preserve internal single
    //    delimiters (`__vchar64_core__`, `**2*2**`), strip triple emphasis
    //    (`***Important***`), and never pair across newlines.
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("__vchar64_core__")),
        QStringLiteral("vchar64_core"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("**2*2**")),
        QStringLiteral("2*2"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("***Important***")),
        QStringLiteral("Important"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("___Important___")),
        QStringLiteral("Important"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("*hello **world***")),
        QStringLiteral("*hello world*"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(QStringLiteral("***\n\ntext **bold**")),
        QStringLiteral("***\n\ntext bold"));
    QCOMPARE(
        AutoUpdater::sanitizeReleaseNotesToPlainText(
            QStringLiteral("src/**/*.cpp\n\n**Breaking**: fix\n\n**Added**: x")),
        QStringLiteral("src/**/*.cpp\n\nBreaking: fix\n\nAdded: x"));
}

QTEST_GUILESS_MAIN(TestClipboardAndNetwork)
#include "tst_clipboard_and_network.moc"
