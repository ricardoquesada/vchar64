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

// Non-blocking Contiki vchar64d TCP framing, uIP window flow control, and
// backpressure (vchar64_net).
//
// Key wire invariants:
// - Zero blocking socket waits: never calls waitForConnected,
//   waitForBytesWritten, or waitForReadyRead on the UI event loop.
// - 1,400-byte uIP window reservation: drainTxQueue() reserves kPingFrameBytes
//   (2 B) inside VCHAR64_SERVER_BUFFER_SIZE so appending TYPE_PING never
//   overflows Contiki's single-MSS receive buffer, and chunks TYPE_SET_CHARS
//   into <= 128 glyphs (1,027 B).
// - Explicit little-endian wire encoding: serializes all 16-bit C64 addresses
//   and counts byte-by-byte via AppendUint16LE() rather than dumping host
//   structs containing pointers.
// - Bitmap mode guard: Contiki vchar64d supports C64 text modes only, so all
//   sync/update slots short-circuit safely (and clear pending queues on mode
//   switch) whenever the active State is in Bitmap Hi-Res or Bitmap Multicolor.

#include "serverpreview.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QAbstractSocket>
#include <QByteArray>
#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>
#include <QtGlobal>

#include "preview/c64previewlayout.h"
#include "serverprotocol.h"
#include "state.h"

namespace {

constexpr quint16 kVicBorderColorRegister = 0xD020U;
constexpr quint16 kVicBackgroundColorRegister = 0xD021U;
constexpr quint16 kVicMulticolor1Register = 0xD022U;
constexpr quint16 kVicMulticolor2Register = 0xD023U;
constexpr quint16 kVicBackgroundColor3Register = 0xD024U;
constexpr quint16 kVicControlRegister1 = 0xD011U;
constexpr quint16 kVicControlRegister2 = 0xD016U;

constexpr uint8_t kVicControl1Standard = 0x1BU;
constexpr uint8_t kVicControl1Extended = 0x5BU;
constexpr uint8_t kVicControlHiRes40Column = 0x08U;
constexpr uint8_t kVicControlMulticolor40Column = 0x18U;

// `server/vchar64d.c` places VIC-II Screen RAM at $A400 (Bank 2, +$2400) and
// Color RAM at $D800.
constexpr quint16 kC64RemappedScreenBase = 0xA400U;
constexpr quint16 kC64ColorRamBase = 0xD800U;

constexpr quint16 kC64TileScreenSliceAddress = static_cast<quint16>(
    kC64RemappedScreenBase + vchar64::kC64TileRegionOffset);
constexpr quint16 kC64TileColorSliceAddress = static_cast<quint16>(
    kC64ColorRamBase + vchar64::kC64TileRegionOffset);

// Appends a 16-bit integer to `packet` in 6510 little-endian byte order.
void AppendUint16LE(QByteArray& packet, quint16 value)
{
    const quint16 little_endian_value = qToLittleEndian<quint16>(value);
    std::array<char, sizeof(quint16)> bytes { };
    std::memcpy(bytes.data(), &little_endian_value, sizeof(little_endian_value));
    packet.append(bytes.data(), static_cast<qsizetype>(bytes.size()));
}

// Builds a little-endian `TYPE_POKE` wire packet writing `value` to `address`.
[[nodiscard]] QByteArray MakePokePacket(quint16 address, uint8_t value)
{
    QByteArray packet;
    packet.reserve(4);
    packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_POKE)));
    AppendUint16LE(packet, address);
    packet.append(static_cast<char>(value));
    return packet;
}

// Builds a little-endian `TYPE_FILL` wire packet filling `count` bytes at
// `address` with `value`.
[[nodiscard]] QByteArray MakeFillPacket(quint16 address, uint8_t value, quint16 count)
{
    QByteArray packet;
    packet.reserve(6);
    packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_FILL)));
    AppendUint16LE(packet, address);
    packet.append(static_cast<char>(value));
    AppendUint16LE(packet, count);
    return packet;
}

// Builds a little-endian `TYPE_SET_MEM` wire packet copying `count` bytes from
// `memory_bytes` to `address`.
[[nodiscard]] QByteArray MakeSetMemPacket(quint16 address, const uint8_t* memory_bytes, quint16 count)
{
    QByteArray packet;
    packet.reserve(5 + static_cast<qsizetype>(count));
    packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_SET_MEM)));
    AppendUint16LE(packet, address);
    AppendUint16LE(packet, count);
    packet.append(reinterpret_cast<const char*>(memory_bytes), static_cast<qsizetype>(count));
    return packet;
}

// Builds a `TYPE_SET_CHAR` wire packet updating one 8-byte glyph at
// `char_index`.
[[nodiscard]] QByteArray MakeSetCharPacket(uint8_t char_index, const uint8_t* char_bytes)
{
    QByteArray packet;
    packet.reserve(10);
    packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_SET_CHAR)));
    packet.append(static_cast<char>(char_index));
    packet.append(reinterpret_cast<const char*>(char_bytes), 8);
    return packet;
}

// Builds a `TYPE_SET_CHARS` wire packet updating `count` consecutive glyphs
// starting at `char_index`.
[[nodiscard]] QByteArray MakeSetCharsChunkPacket(
    uint8_t char_index,
    const uint8_t* char_buffer,
    uint8_t count)
{
    const qsizetype payload_bytes = static_cast<qsizetype>(count) * 8;
    QByteArray packet;
    packet.reserve(3 + payload_bytes);
    packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_SET_CHARS)));
    packet.append(static_cast<char>(char_index));
    packet.append(static_cast<char>(count));
    packet.append(reinterpret_cast<const char*>(char_buffer), payload_bytes);
    return packet;
}

// Extracts the low 4-bit C64 VIC-II color nibble for a global pen index.
[[nodiscard]] uint8_t MaskedGlobalPenColor(const State& state, int pen)
{
    return static_cast<uint8_t>(
        static_cast<unsigned int>(state.getGlobalColorForPen(pen)) & 0x0FU);
}

} // namespace

ServerPreview* ServerPreview::_instance = nullptr;

ServerPreview* ServerPreview::getInstance()
{
    if (_instance == nullptr) {
        _instance = new ServerPreview();
        static bool post_routine_registered = false;
        if (!post_routine_registered) {
            qAddPostRoutine(&ServerPreview::deleteInstance);
            post_routine_registered = true;
        }
    }
    return _instance;
}

void ServerPreview::deleteInstance()
{
    delete _instance;
    _instance = nullptr;
}

ServerPreview::ServerPreview(QObject* parent)
    : QObject(parent)
{
    _connectTimer.setSingleShot(true);
    _connectTimer.setInterval(kConnectTimeoutMs);
    QObject::connect(&_connectTimer, &QTimer::timeout, this, &ServerPreview::onConnectTimeout);

    _pongTimer.setSingleShot(true);
    _pongTimer.setInterval(kPongTimeoutMs);
    QObject::connect(&_pongTimer, &QTimer::timeout, this, &ServerPreview::onPongTimeout);
}

ServerPreview::~ServerPreview()
{
    detachStateConnections();
    _connectTimer.stop();
    _pongTimer.stop();
    if (_socket) {
        _socket->disconnect(this);
        _socket->abort();
        _socket.reset();
    }
    if (_instance == this) {
        _instance = nullptr;
    }
}

void ServerPreview::setActiveState(const State* state)
{
    if (_activeState == state) {
        return;
    }

    detachStateConnections();
    _activeState = state;

    if (_activeState == nullptr) {
        _txQueue.clear();
        _queuedBytes = 0;
        _fullSyncPending = false;
        _lastSentColorRam.reset();
        _lastSentGlobalFg.reset();
        _lastSentTileScreen.reset();
        _lastSentCharset.reset();
        return;
    }

    _stateConnections.reserve(10);
    _stateConnections.push_back(
        QObject::connect(_activeState, &State::charsetUpdated, this, &ServerPreview::charsetUpdated));
    _stateConnections.push_back(
        QObject::connect(_activeState, &State::bytesUpdated, this, &ServerPreview::bytesUpdated));
    _stateConnections.push_back(
        QObject::connect(_activeState, &State::tileUpdated, this, &ServerPreview::tileUpdated));
    _stateConnections.push_back(
        QObject::connect(
            _activeState,
            &State::colorPropertiesUpdated,
            this,
            &ServerPreview::colorPropertiesUpdated));
    _stateConnections.push_back(
        QObject::connect(
            _activeState,
            &State::charColorUpdated,
            this,
            &ServerPreview::charColorUpdated));
    _stateConnections.push_back(
        QObject::connect(
            _activeState,
            &State::characterModeChanged,
            this,
            &ServerPreview::characterModeUpdated));
    _stateConnections.push_back(
        QObject::connect(
            _activeState,
            &State::tilePropertiesUpdated,
            this,
            &ServerPreview::tilePropertiesUpdated));
    _stateConnections.push_back(
        QObject::connect(
            _activeState,
            &State::tileCompositionUpdated,
            this,
            &ServerPreview::tileCompositionUpdated));
    _stateConnections.push_back(
        QObject::connect(_activeState, &QObject::destroyed, this, [this, state]() {
            if (_activeState == state) {
                setActiveState(nullptr);
            }
        }));

    if (isConnected()) {
        requestFullSync();
    }
}

void ServerPreview::connectPreview(const QString& host, quint16 port)
{
    const QString trimmed_host = host.trimmed();
    if (trimmed_host.isEmpty() || port == 0U) {
        emit previewError(tr("Invalid live preview host or port."));
        return;
    }

    bool notify_disconnect = false;
    if (_socket) {
        std::unique_ptr<QTcpSocket> old_socket = std::move(_socket);
        old_socket->disconnect(this);
        notify_disconnect = (old_socket->state() == QAbstractSocket::ConnectedState);
        old_socket->abort();
        old_socket->setParent(this);
        old_socket.release()->deleteLater();
    }
    resetTransportState();
    if (notify_disconnect) {
        emit previewDisconnected();
    }

    _socket = _socketFactory ? _socketFactory() : nullptr;
    if (!_socket) {
        _socket = std::make_unique<QTcpSocket>();
    }
    _socket->setReadBufferSize(kSocketReadBufferBytes);
    QObject::connect(_socket.get(), &QTcpSocket::connected, this, &ServerPreview::onConnected);
    QObject::connect(
        _socket.get(),
        &QTcpSocket::disconnected,
        this,
        &ServerPreview::onDisconnected);
    QObject::connect(_socket.get(), &QTcpSocket::readyRead, this, &ServerPreview::onReadyRead);
    QObject::connect(
        _socket.get(),
        &QAbstractSocket::errorOccurred,
        this,
        &ServerPreview::onSocketError);

    _connectTimer.start();
    _socket->connectToHost(trimmed_host, port);
}

void ServerPreview::disconnectPreview()
{
    resetTransportState();
    if (!_socket) {
        return;
    }

    const QAbstractSocket::SocketState socket_state = _socket->state();
    if (socket_state == QAbstractSocket::ConnectedState && _socket->bytesToWrite() == 0) {
        _socket->disconnectFromHost();
        return;
    }
    if (socket_state != QAbstractSocket::UnconnectedState) {
        // Abort immediately when connecting, closing, or connected with unsent
        // buffered bytes so a hung C64 cannot stall the socket in ClosingState.
        // Track whether `abort()` synchronously triggered `onDisconnected()` so
        // `previewDisconnected()` is emitted exactly once.
        bool disconnected_emitted = false;
        const QPointer<ServerPreview> self(this);
        const QMetaObject::Connection probe = QObject::connect(
            this,
            &ServerPreview::previewDisconnected,
            this,
            [&disconnected_emitted]() { disconnected_emitted = true; });
        _socket->abort();
        QObject::disconnect(probe);
        if (!disconnected_emitted && self != nullptr) {
            emit previewDisconnected();
        }
    }
}

bool ServerPreview::isConnected() const
{
    return _socket != nullptr && _socket->state() == QAbstractSocket::ConnectedState;
}

bool ServerPreview::isConnecting() const
{
    if (_socket == nullptr) {
        return false;
    }
    const QAbstractSocket::SocketState socket_state = _socket->state();
    return socket_state == QAbstractSocket::HostLookupState
        || socket_state == QAbstractSocket::ConnectingState;
}

void ServerPreview::setConnectTimeoutMs(int timeout_ms) noexcept
{
    _connectTimer.setInterval(std::max(1, timeout_ms));
}

void ServerPreview::setPongTimeoutMs(int timeout_ms) noexcept
{
    _pongTimer.setInterval(std::max(1, timeout_ms));
}

void ServerPreview::setSocketFactory(SocketFactory factory)
{
    _socketFactory = std::move(factory);
}

void ServerPreview::requestFullSync()
{
    if (!isConnected() || _activeState == nullptr) {
        return;
    }

    _txQueue.clear();
    _queuedBytes = 0;

    if (_activeState->isBitmapMode()) {
        _fullSyncPending = false;
        _hasSyncedMode = false;
        _lastSentColorRam.reset();
        _lastSentGlobalFg.reset();
        _lastSentTileScreen.reset();
        _lastSentCharset.reset();
        return;
    }

    if (_awaitingPong) {
        _fullSyncPending = true;
        _lastSentColorRam.reset();
        _lastSentGlobalFg.reset();
        _lastSentTileScreen.reset();
        _lastSentCharset.reset();
        return;
    }

    _fullSyncPending = false;
    enqueueFullSyncPackets();
    drainTxQueue();
}

void ServerPreview::charsetUpdated()
{
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }
    enqueueCharsetPackets();
}

void ServerPreview::bytesUpdated(int byte_offset, int byte_count)
{
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }

    const int max_bytes = _activeState->isExtendedColorMode()
        ? State::ECM_CHAR_BUFFER_SIZE
        : State::CHAR_BUFFER_SIZE;
    if (byte_offset < 0 || byte_count <= 0 || byte_offset >= max_bytes) {
        return;
    }

    const int clamped_end = byte_offset + std::min(byte_count, max_bytes - byte_offset);
    const int first_char = byte_offset / 8;
    const int end_char_exclusive = (clamped_end + 7) / 8;
    const int char_count = end_char_exclusive - first_char;
    if (char_count <= 0) {
        return;
    }

    _lastSentCharset.reset();
    protoSetChars(first_char, _activeState->getCharAtIndex(first_char), char_count);
}

void ServerPreview::tileUpdated(int tile_index)
{
    if (!isConnected()
        || _activeState == nullptr
        || _activeState->isBitmapMode()
        || !_activeState->isValidTileIndex(tile_index)) {
        return;
    }

    const State::TileProperties tile_properties = _activeState->getTileProperties();
    const int tile_width = tile_properties.size.width();
    const int tile_height = tile_properties.size.height();
    // Deduplicate physical glyph slots so self-aliased ECM or Arbitrary tiles emit each modified char once.
    std::bitset<256> sent_chars;

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = _activeState->getTileCharIndex(tile_index, sub_x, sub_y);
            if (char_index < 0 || char_index >= 256) {
                continue;
            }
            const int effective_char = _activeState->effectiveCharIndex(char_index);
            const size_t bit_index = static_cast<size_t>(effective_char);
            if (!sent_chars.test(bit_index)) {
                sent_chars.set(bit_index);
                _lastSentCharset.reset();
                protoSetChar(effective_char, _activeState->getCharAtIndex(effective_char));
            }
        }
    }
}

void ServerPreview::colorPropertiesUpdated(int pen)
{
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }

    switch (pen) {
    case State::PEN_BACKGROUND:
        enqueueBackgroundColorPackets();
        break;
    case State::PEN_MULTICOLOR1:
        enqueueMulticolor1Packet();
        break;
    case State::PEN_MULTICOLOR2:
        enqueueMulticolor2Packet();
        break;
    case State::PEN_FOREGROUND:
        if (_activeState->getForegroundColorMode() != State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            enqueueForegroundColorPackets();
        }
        break;
    case State::PEN_BACKGROUND3:
        enqueueBackgroundColor3Packet();
        break;
    default:
        break;
    }
}

void ServerPreview::charColorUpdated(int char_index)
{
    Q_UNUSED(char_index);
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }
    if (_activeState->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        enqueueForegroundColorPackets();
    }
}

void ServerPreview::characterModeUpdated(State::CharacterMode mode)
{
    Q_UNUSED(mode);
    if (!isConnected() || _activeState == nullptr) {
        return;
    }
    if (_activeState->isBitmapMode()) {
        _txQueue.clear();
        _queuedBytes = 0;
        _fullSyncPending = false;
        _hasSyncedMode = false;
        _lastSentColorRam.reset();
        _lastSentGlobalFg.reset();
        _lastSentTileScreen.reset();
        _lastSentCharset.reset();
        return;
    }

    // Leaving Bitmap (never synced) or ECM (only 64 chars synced) requires a full resync
    // so chars 64..255, Color RAM, and Screen RAM match the active State. Switching between
    // standard 256-char text modes only needs the two $D011/$D016 control register pokes.
    if (!_hasSyncedMode || _lastSyncedMode == State::CHARACTER_MODE_EXTENDED_COLOR) {
        requestFullSync();
        return;
    }

    _lastSyncedMode = _activeState->characterMode();
    enqueueColorModePacket();
}

void ServerPreview::tilePropertiesUpdated()
{
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }
    enqueueTilesScreenPacket();
    enqueueForegroundColorPackets();
}

void ServerPreview::tileCompositionUpdated(int tile_index)
{
    Q_UNUSED(tile_index);
    if (!isConnected() || _activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }
    enqueueTilesScreenPacket();
    enqueueForegroundColorPackets();
}

void ServerPreview::onConnected()
{
    resetTransportState();
    emit previewConnected();

    if (_activeState != nullptr && !_activeState->isBitmapMode()) {
        enqueueFullSyncPackets();
        drainTxQueue();
    }
}

void ServerPreview::onDisconnected()
{
    resetTransportState();
    emit previewDisconnected();
}

void ServerPreview::onReadyRead()
{
    if (!_socket) {
        return;
    }

    const QTcpSocket* const active_socket = _socket.get();
    const QByteArray incoming = _socket->readAll();
    _rxBytesReceived += static_cast<uint64_t>(incoming.size());
    _rxBuffer.append(incoming);
    if (_rxBuffer.size() > kMaxRxBufferBytes) {
        abortTransport(tr("Unexpected protocol response from C64 live preview daemon."));
        return;
    }

    qsizetype offset = 0;
    while (offset < _rxBuffer.size()) {
        const uint8_t frame_type = static_cast<uint8_t>(_rxBuffer.at(offset));
        if (frame_type != static_cast<uint8_t>(TYPE_PONG)) {
            abortTransport(tr("Unexpected protocol response from C64 live preview daemon."));
            return;
        }
        if ((_rxBuffer.size() - offset) < kPingFrameBytes) {
            break;
        }

        const uint8_t token = static_cast<uint8_t>(_rxBuffer.at(offset + 1));
        offset += kPingFrameBytes;

        if (_awaitingPong && token == _expectedPongToken) {
            _pongTimer.stop();
            _awaitingPong = false;
            _inFlightBytes = 0;
            drainTxQueue();
            if (_socket.get() != active_socket || !isConnected()) {
                return;
            }
        }
    }
    if (offset > 0) {
        _rxBuffer.remove(0, offset);
    }
}

void ServerPreview::onSocketError(QAbstractSocket::SocketError socket_error)
{
    Q_UNUSED(socket_error);
    const QString error_message = _socket
        ? _socket->errorString()
        : tr("Unknown TCP socket error.");
    abortTransport(error_message);
}

void ServerPreview::onConnectTimeout()
{
    if (!isConnecting()) {
        return;
    }
    abortTransport(tr("Timed out connecting to C64 live preview daemon."));
}

void ServerPreview::onPongTimeout()
{
    if (!_awaitingPong) {
        return;
    }
    abortTransport(tr("Timed out waiting for C64 live preview PONG acknowledgment."));
}

void ServerPreview::detachStateConnections()
{
    for (const QMetaObject::Connection& connection : _stateConnections) {
        QObject::disconnect(connection);
    }
    _stateConnections.clear();
}

void ServerPreview::resetTransportState() noexcept
{
    _connectTimer.stop();
    _pongTimer.stop();
    _txQueue.clear();
    _queuedBytes = 0;
    _rxBuffer.clear();
    _rxBytesReceived = 0ULL;
    _inFlightBytes = 0;
    _awaitingPong = false;
    _fullSyncPending = false;
    _enqueueingFullSync = false;
    _hasSyncedMode = false;
    _lastSentColorRam.reset();
    _lastSentGlobalFg.reset();
    _lastSentTileScreen.reset();
    _lastSentCharset.reset();
}

void ServerPreview::abortTransport(const QString& error_message)
{
    resetTransportState();

    // Detach and abort `_socket` before emitting `previewError` so slots observe
    // disconnected state immediately and can safely invoke `connectPreview()`
    // re-entrantly without the newly created socket being aborted.
    bool was_connected = false;
    if (_socket) {
        std::unique_ptr<QTcpSocket> old_socket = std::move(_socket);
        was_connected = (old_socket->state() == QAbstractSocket::ConnectedState);
        old_socket->disconnect(this);
        if (old_socket->state() != QAbstractSocket::UnconnectedState) {
            old_socket->abort();
        }
        old_socket->setParent(this);
        old_socket.release()->deleteLater();
    }

    const QPointer<ServerPreview> self(this);
    emit previewError(error_message);
    if (was_connected && self != nullptr && !_socket) {
        emit previewDisconnected();
    }
}

void ServerPreview::enqueueFullSyncPackets()
{
    if (_activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }

    _hasSyncedMode = true;
    _lastSyncedMode = _activeState->characterMode();
    _lastSentColorRam.reset();
    _lastSentGlobalFg.reset();
    _lastSentTileScreen.reset();
    _lastSentCharset.reset();
    _enqueueingFullSync = true;
    enqueueCharsetPackets();
    enqueueAllColorPackets();
    enqueueTilesScreenPacket();
    _enqueueingFullSync = false;
}

void ServerPreview::enqueuePacket(QByteArray packet)
{
    if (!isConnected() || packet.isEmpty()) {
        return;
    }

    // While coalescing stalled-modem backpressure, drop redundant intermediate
    // deltas; the full active State will be materialized as soon as TYPE_PONG
    // arrives.
    if (_fullSyncPending && !_enqueueingFullSync) {
        return;
    }

    const size_t packet_bytes = static_cast<size_t>(packet.size());
    if (!_enqueueingFullSync && (_queuedBytes + packet_bytes > kMaxBackpressureBytes)) {
        _txQueue.clear();
        _queuedBytes = 0;
        _fullSyncPending = true;
        if (!_awaitingPong) {
            sendPingBarrier();
        }
        return;
    }

    _queuedBytes += packet_bytes;
    _txQueue.push_back(std::move(packet));

    if (!_enqueueingFullSync) {
        drainTxQueue();
    }
}

void ServerPreview::drainTxQueue()
{
    if (!isConnected() || _awaitingPong) {
        return;
    }

    if (_fullSyncPending && _txQueue.empty()) {
        _fullSyncPending = false;
        enqueueFullSyncPackets();
    }

    const QTcpSocket* const active_socket = _socket.get();
    bool write_failed = false;
    bool need_ping_barrier = false;

    while (!_txQueue.empty()) {
        const QByteArray& next_packet = _txQueue.front();
        const int packet_size = static_cast<int>(next_packet.size());

        // Reserve 2 bytes inside Contiki's 1,400-byte uIP receive window so the
        // TYPE_PING synchronization frame itself never pushes in-flight bytes >
        // 1,400.
        if (_inFlightBytes > 0 && (_inFlightBytes + packet_size + kPingFrameBytes) > kContikiWindowBytes) {
            need_ping_barrier = true;
            break;
        }

        QByteArray packet = std::move(_txQueue.front());
        _txQueue.pop_front();
        _queuedBytes -= static_cast<size_t>(packet.size());

        if (!writeRawToSocket(packet)) {
            write_failed = (_socket.get() == active_socket);
            break;
        }
        if (_socket.get() != active_socket) {
            return;
        }

        if ((_inFlightBytes + kPingFrameBytes) >= kContikiWindowBytes
            && (!_txQueue.empty() || _fullSyncPending)) {
            need_ping_barrier = true;
            break;
        }
    }

    if (write_failed) {
        const QString error_message = (_socket != nullptr && !_socket->errorString().isEmpty())
            ? _socket->errorString()
            : tr("Unknown TCP socket error.");
        abortTransport(error_message);
        return;
    }

    if (need_ping_barrier) {
        sendPingBarrier();
    }
}

void ServerPreview::sendPingBarrier()
{
    if (!isConnected() || _awaitingPong) {
        return;
    }

    const uint8_t token = _nextPingToken++;
    QByteArray ping_packet;
    ping_packet.reserve(kPingFrameBytes);
    ping_packet.append(static_cast<char>(static_cast<uint8_t>(TYPE_PING)));
    ping_packet.append(static_cast<char>(token));

    _expectedPongToken = token;
    _awaitingPong = true;
    const QTcpSocket* const active_socket = _socket.get();
    if (!writeRawToSocket(ping_packet)) {
        if (_socket.get() == active_socket) {
            const QString error_message = (_socket != nullptr && !_socket->errorString().isEmpty())
                ? _socket->errorString()
                : tr("Unknown TCP socket error.");
            abortTransport(error_message);
        }
        return;
    }
    if (_socket.get() != active_socket) {
        return;
    }
    _pongTimer.start();
}

bool ServerPreview::writeRawToSocket(const QByteArray& bytes)
{
    if (!_socket) {
        return false;
    }
    if (bytes.isEmpty()) {
        return true;
    }
    const qint64 written = _socket->write(bytes);
    if (written != static_cast<qint64>(bytes.size())) {
        return false;
    }
    _inFlightBytes += static_cast<int>(written);
    return true;
}

void ServerPreview::protoPoke(quint16 address, uint8_t value)
{
    enqueuePacket(MakePokePacket(address, value));
}

void ServerPreview::protoFill(quint16 address, uint8_t value, quint16 count)
{
    enqueuePacket(MakeFillPacket(address, value, count));
}

void ServerPreview::protoSetMem(quint16 address, const uint8_t* memory_bytes, quint16 count)
{
    if (memory_bytes == nullptr || count == 0U) {
        return;
    }
    enqueuePacket(MakeSetMemPacket(address, memory_bytes, count));
}

void ServerPreview::protoSetChar(int char_index, const uint8_t* char_buffer)
{
    if (char_buffer == nullptr || char_index < 0 || char_index >= 256) {
        return;
    }
    enqueuePacket(MakeSetCharPacket(static_cast<uint8_t>(char_index), char_buffer));
}

void ServerPreview::protoSetChars(int char_index, const uint8_t* char_buffer, int total_chars)
{
    if (char_buffer == nullptr || char_index < 0 || char_index >= 256 || total_chars <= 0) {
        return;
    }

    int remaining = std::min(total_chars, 256 - char_index);
    int current_index = char_index;
    const uint8_t* current_char_bytes = char_buffer;

    while (remaining > 0) {
        const int chunk_chars = std::min(remaining, kMaxCharsPerPacket);
        enqueuePacket(MakeSetCharsChunkPacket(
            static_cast<uint8_t>(current_index),
            current_char_bytes,
            static_cast<uint8_t>(chunk_chars)));
        current_index += chunk_chars;
        current_char_bytes += static_cast<ptrdiff_t>(chunk_chars) * 8;
        remaining -= chunk_chars;
    }
}

void ServerPreview::enqueueBackgroundColorPackets()
{
    if (_activeState == nullptr) {
        return;
    }
    const uint8_t background_color = MaskedGlobalPenColor(*_activeState, State::PEN_BACKGROUND);
    protoPoke(kVicBorderColorRegister, background_color);
    protoPoke(kVicBackgroundColorRegister, background_color);
}

void ServerPreview::enqueueMulticolor1Packet()
{
    if (_activeState == nullptr) {
        return;
    }
    protoPoke(kVicMulticolor1Register, MaskedGlobalPenColor(*_activeState, State::PEN_MULTICOLOR1));
}

void ServerPreview::enqueueMulticolor2Packet()
{
    if (_activeState == nullptr) {
        return;
    }
    protoPoke(kVicMulticolor2Register, MaskedGlobalPenColor(*_activeState, State::PEN_MULTICOLOR2));
}

void ServerPreview::enqueueBackgroundColor3Packet()
{
    if (_activeState == nullptr) {
        return;
    }
    protoPoke(kVicBackgroundColor3Register, MaskedGlobalPenColor(*_activeState, State::PEN_BACKGROUND3));
}

void ServerPreview::enqueueForegroundColorPackets()
{
    if (_activeState == nullptr || (_fullSyncPending && !_enqueueingFullSync)) {
        return;
    }

    const State::ForegroundColorMode foreground_mode = _activeState->getForegroundColorMode();
    if (foreground_mode != State::FOREGROUND_COLOR_PER_TILE
        && foreground_mode != State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        const uint8_t foreground_color = MaskedGlobalPenColor(*_activeState, State::PEN_FOREGROUND);
        if (!_enqueueingFullSync
            && _lastSentGlobalFg.has_value()
            && *_lastSentGlobalFg == foreground_color) {
            return;
        }
        _lastSentColorRam.reset();
        _lastSentGlobalFg = foreground_color;
        protoFill(kC64ColorRamBase, foreground_color, static_cast<quint16>(vchar64::kC64ScreenBytes));
        return;
    }

    const vchar64::C64ScreenBuffer color_ram = vchar64::buildC64PreviewColorRam(*_activeState);
    if (!_enqueueingFullSync
        && _lastSentColorRam.has_value()
        && *_lastSentColorRam == color_ram) {
        return;
    }
    _lastSentGlobalFg.reset();
    _lastSentColorRam = color_ram;
    protoSetMem(
        kC64ColorRamBase,
        color_ram.data(),
        static_cast<quint16>(vchar64::kC64CharsetRegionBytes));
    protoSetMem(
        kC64TileColorSliceAddress,
        color_ram.data() + vchar64::kC64TileRegionOffset,
        static_cast<quint16>(vchar64::kC64TileRegionBytes));
}

void ServerPreview::enqueueColorModePacket()
{
    if (_activeState == nullptr || _activeState->isBitmapMode()) {
        return;
    }

    switch (_activeState->characterMode()) {
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        // Clear MCM ($D016 bit 4) before setting ECM ($D011 bit 6) so the
        // VIC-II never momentarily enters Invalid Display Mode #5 (ECM=1 && MCM=1).
        protoPoke(kVicControlRegister2, kVicControlHiRes40Column);
        protoPoke(kVicControlRegister1, kVicControl1Extended);
        break;
    case State::CHARACTER_MODE_MULTICOLOR:
        // Clear ECM ($D011 bit 6) before setting MCM ($D016 bit 4) so the
        // VIC-II never momentarily enters Invalid Display Mode #5 (ECM=1 && MCM=1).
        protoPoke(kVicControlRegister1, kVicControl1Standard);
        protoPoke(kVicControlRegister2, kVicControlMulticolor40Column);
        break;
    case State::CHARACTER_MODE_BITMAP_HIRES:
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return;
    case State::CHARACTER_MODE_HIRES:
    default:
        protoPoke(kVicControlRegister2, kVicControlHiRes40Column);
        protoPoke(kVicControlRegister1, kVicControl1Standard);
        break;
    }
}

void ServerPreview::enqueueAllColorPackets()
{
    enqueueBackgroundColorPackets();
    enqueueMulticolor1Packet();
    enqueueMulticolor2Packet();
    enqueueBackgroundColor3Packet();
    enqueueForegroundColorPackets();
    enqueueColorModePacket();
}

void ServerPreview::enqueueCharsetPackets()
{
    if (_activeState == nullptr || (_fullSyncPending && !_enqueueingFullSync)) {
        return;
    }
    const State::CharsetBuffer& charset = _activeState->getCharsetBuffer();
    const int char_count = _activeState->isExtendedColorMode()
        ? State::ECM_CHAR_COUNT
        : 256;
    const qsizetype byte_count = static_cast<qsizetype>(char_count) * 8;
    if (static_cast<size_t>(byte_count) > charset.size()) {
        return;
    }
    const QByteArray charset_slice(
        reinterpret_cast<const char*>(charset.data()),
        byte_count);
    if (!_enqueueingFullSync
        && _lastSentCharset.has_value()
        && *_lastSentCharset == charset_slice) {
        return;
    }
    _lastSentCharset = charset_slice;
    protoSetChars(0, charset.data(), char_count);
}

void ServerPreview::enqueueTilesScreenPacket()
{
    if (_activeState == nullptr || (_fullSyncPending && !_enqueueingFullSync)) {
        return;
    }
    const vchar64::C64ScreenBuffer screen = vchar64::buildC64PreviewScreen(*_activeState);
    const QByteArray tile_screen_slice(
        reinterpret_cast<const char*>(screen.data() + vchar64::kC64TileRegionOffset),
        static_cast<qsizetype>(vchar64::kC64TileRegionBytes));
    if (!_enqueueingFullSync
        && _lastSentTileScreen.has_value()
        && *_lastSentTileScreen == tile_screen_slice) {
        return;
    }
    _lastSentTileScreen = tile_screen_slice;
    protoSetMem(
        kC64TileScreenSliceAddress,
        reinterpret_cast<const uint8_t*>(tile_screen_slice.constData()),
        static_cast<quint16>(vchar64::kC64TileRegionBytes));
}
