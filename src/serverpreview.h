/****************************************************************************
Copyright 2015-2026 Ricardo Quesada
Copyright 2015 Henning Bekel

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

#ifndef VCHAR64_SERVERPREVIEW_H_
#define VCHAR64_SERVERPREVIEW_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <QAbstractSocket>
#include <QByteArray>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtGlobal>

#include "preview/c64previewlayout.h"
#include "serverprotocol.h"
#include "state.h"

QT_BEGIN_NAMESPACE
class QTcpSocket;
QT_END_NAMESPACE

// Asynchronous TCP live-preview client for Contiki server/vchar64d.c.
//
// Bridges active State document mutations over TCP port 6464 to real Commodore
// 64 hardware (RR-Net, Ultimate64, 64NIC+) or VICE using non-blocking
// event-loop I/O. Enforces Contiki's 1,400-byte uIP receive window via 2-byte
// TYPE_PING / TYPE_PONG barriers, splits TYPE_SET_CHARS transfers into
// <= 128-glyph packets, caps inbound receive buffering, enforces connection
// and PONG watchdogs, and bounds queued delta memory to 256 KiB under
// stalled-modem backpressure by coalescing into _fullSyncPending. Because
// vchar64d supports C64 text modes only, Bitmap modes
// (CHARACTER_MODE_BITMAP_HIRES / CHARACTER_MODE_BITMAP_MULTICOLOR) are safely
// treated as guarded no-ops.
class ServerPreview : public QObject {
    Q_OBJECT

public:
    // Factory creating the `QTcpSocket` used by `connectPreview()` (overridable
    // by tests to exercise transport write-failure recovery deterministically).
    using SocketFactory = std::function<std::unique_ptr<QTcpSocket>()>;

    // Maximum bytes (1,400) transmitted per window, including the trailing
    // 2-byte TYPE_PING.
    static constexpr int kContikiWindowBytes = VCHAR64_SERVER_BUFFER_SIZE;
    // Wire size in bytes (2) of a TYPE_PING or TYPE_PONG barrier frame.
    static constexpr int kPingFrameBytes = 2;
    // Maximum glyphs (128, 1,027 wire bytes) per TYPE_SET_CHARS packet so each
    // packet fits within 1,398 bytes.
    static constexpr int kMaxCharsPerPacket = 128;
    // Maximum queued delta bytes (256 KiB) before pending edits coalesce into
    // a single _fullSyncPending.
    static constexpr size_t kMaxBackpressureBytes = 256U * 1024U;
    // Default timeout (10,000 ms) waiting for TCP connect handshake completion.
    static constexpr int kConnectTimeoutMs = 10000;
    // Default watchdog timeout (10,000 ms) waiting for TYPE_PONG before
    // declaring the link stalled.
    static constexpr int kPongTimeoutMs = 10000;
    // Maximum bytes accepted into _rxBuffer before aborting a misbehaving peer.
    static constexpr qsizetype kMaxRxBufferBytes = 64;
    // Socket read-buffer ceiling (256 bytes) bounding kernel-to-Qt receive
    // buffering.
    static constexpr qint64 kSocketReadBufferBytes = 256;

    static ServerPreview* getInstance();
    static void deleteInstance();

    explicit ServerPreview(QObject* parent = nullptr);
    ~ServerPreview() override;

    void setActiveState(const State* state);
    [[nodiscard]] const State* activeState() const noexcept { return _activeState; }

    void connectPreview(
        const QString& host,
        quint16 port = static_cast<quint16>(VCHAR64_SERVER_LISTEN_PORT));
    void disconnectPreview();
    [[nodiscard]] bool isConnected() const;
    [[nodiscard]] bool isConnecting() const;

    // Overrides the TCP connect timeout in milliseconds (clamped to >= 1 ms;
    // for tests).
    void setConnectTimeoutMs(int timeoutMs) noexcept;
    // Overrides the PONG watchdog timeout in milliseconds (clamped to >= 1 ms;
    // for tests).
    void setPongTimeoutMs(int timeoutMs) noexcept;
    // Installs a custom `QTcpSocket` factory used for subsequent connections
    // (falls back to a default `QTcpSocket` when empty or returning `nullptr`).
    void setSocketFactory(SocketFactory factory);

    // Returns total bytes currently buffered in _txQueue awaiting Contiki
    // window credit.
    [[nodiscard]] size_t queuedBytes() const noexcept { return _queuedBytes; }
    // Returns true when transmit is paused awaiting a 2-byte TYPE_PONG
    // matching _expectedPongToken.
    [[nodiscard]] bool isAwaitingPong() const noexcept { return _awaitingPong; }
    // Returns true when backpressure dropped intermediate deltas in favor of a
    // coalesced full sync.
    [[nodiscard]] bool isFullSyncPending() const noexcept { return _fullSyncPending; }
    // Returns total inbound wire bytes read from the peer socket on the active
    // connection (for deterministic loopback tests).
    [[nodiscard]] uint64_t rxBytesReceived() const noexcept { return _rxBytesReceived; }

public slots:
    void requestFullSync();
    void charsetUpdated();
    void bytesUpdated(int pos, int count);
    void tileUpdated(int tileIndex);
    void colorPropertiesUpdated(int pen);
    void charColorUpdated(int charIndex);
    // Triggers a full text-mode resync on text mode transitions; clears queues
    // as a guarded no-op in Bitmap modes.
    void characterModeUpdated(State::CharacterMode mode);
    void tilePropertiesUpdated();
    void tileCompositionUpdated(int tileIndex);

signals:
    void previewConnected();
    void previewDisconnected();
    void previewError(const QString& message);

private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onSocketError(QAbstractSocket::SocketError socketError);
    void onConnectTimeout();
    void onPongTimeout();

private:
    void detachStateConnections();
    void resetTransportState() noexcept;
    void abortTransport(const QString& errorMessage);
    void enqueueFullSyncPackets();

    void enqueuePacket(QByteArray packet);
    void drainTxQueue();
    void sendPingBarrier();
    [[nodiscard]] bool writeRawToSocket(const QByteArray& bytes);

    // Wire-packet emitters.
    void protoPoke(quint16 address, uint8_t value);
    void protoFill(quint16 address, uint8_t value, quint16 count);
    void protoSetMem(quint16 address, const uint8_t* data, quint16 count);
    void protoSetChar(int charIndex, const uint8_t* charBuffer);
    void protoSetChars(int charIndex, const uint8_t* charBuffer, int totalChars);

    void enqueueBackgroundColorPackets();
    void enqueueMulticolor1Packet();
    void enqueueMulticolor2Packet();
    void enqueueBackgroundColor3Packet();
    void enqueueForegroundColorPackets();
    void enqueueColorModePacket();
    void enqueueAllColorPackets();
    void enqueueCharsetPackets();
    void enqueueTilesScreenPacket();

    const State* _activeState = nullptr;
    std::vector<QMetaObject::Connection> _stateConnections;

    std::unique_ptr<QTcpSocket> _socket;
    SocketFactory _socketFactory;
    QTimer _connectTimer;
    QTimer _pongTimer;

    std::deque<QByteArray> _txQueue;
    size_t _queuedBytes = 0;
    QByteArray _rxBuffer;
    uint64_t _rxBytesReceived = 0ULL;

    int _inFlightBytes = 0;
    bool _awaitingPong = false;
    bool _fullSyncPending = false;
    bool _enqueueingFullSync = false;
    bool _hasSyncedMode = false;
    State::CharacterMode _lastSyncedMode = State::CHARACTER_MODE_HIRES;
    std::optional<vchar64::C64ScreenBuffer> _lastSentColorRam;
    std::optional<uint8_t> _lastSentGlobalFg;
    std::optional<QByteArray> _lastSentTileScreen;
    std::optional<QByteArray> _lastSentCharset;
    uint8_t _expectedPongToken = 0;
    uint8_t _nextPingToken = 0;

    static ServerPreview* _instance;
};

#endif // VCHAR64_SERVERPREVIEW_H_
