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

#include "preview/vicemonitorpreview.h"

#include <algorithm>
#include <array>

#include <QTcpSocket>
#include <QtEndian>

namespace {

[[nodiscard]] constexpr uint8_t MaskNibble(int value) noexcept
{
    return static_cast<uint8_t>(static_cast<unsigned int>(value) & 0x0FU);
}

void AppendUint16LE(QByteArray* out, uint16_t value)
{
    std::array<uint8_t, 2> buf { };
    qToLittleEndian<quint16>(value, buf.data());
    out->append(reinterpret_cast<const char*>(buf.data()), 2);
}

void AppendUint32LE(QByteArray* out, uint32_t value)
{
    std::array<uint8_t, 4> buf { };
    qToLittleEndian<quint32>(value, buf.data());
    out->append(reinterpret_cast<const char*>(buf.data()), 4);
}

} // namespace

ViceMonitorPreview* ViceMonitorPreview::_instance = nullptr;

ViceMonitorPreview* ViceMonitorPreview::getInstance()
{
    if (_instance == nullptr) {
        _instance = new ViceMonitorPreview();
    }
    return _instance;
}

void ViceMonitorPreview::deleteInstance()
{
    delete _instance;
    _instance = nullptr;
}

ViceMonitorPreview::ViceMonitorPreview(QObject* parent)
    : QObject(parent)
    , _socket(std::make_unique<QTcpSocket>(this))
{
    _connectTimer.setSingleShot(true);
    _connectTimer.setInterval(kConnectTimeoutMs);
    connect(&_connectTimer, &QTimer::timeout, this, &ViceMonitorPreview::onConnectTimeout);

    _syncDebounceTimer.setSingleShot(true);
    _syncDebounceTimer.setInterval(kDebounceMs);
    connect(&_syncDebounceTimer, &QTimer::timeout, this, &ViceMonitorPreview::flushFullSync);

    connect(_socket.get(), &QTcpSocket::connected, this, &ViceMonitorPreview::onConnected);
    connect(_socket.get(), &QTcpSocket::disconnected, this, &ViceMonitorPreview::onDisconnected);
    connect(_socket.get(), &QTcpSocket::readyRead, this, &ViceMonitorPreview::onReadyRead);
    connect(_socket.get(), &QTcpSocket::errorOccurred, this, &ViceMonitorPreview::onSocketError);
}

ViceMonitorPreview::~ViceMonitorPreview()
{
    detachStateConnections();
    disconnectPreview();
}

void ViceMonitorPreview::setActiveState(const State* state)
{
    if (_activeState == state) {
        return;
    }
    detachStateConnections();
    _activeState = state;
    if (_activeState == nullptr) {
        return;
    }

    auto bind = [this](auto signal_ptr) {
        _stateConnections.push_back(connect(_activeState, signal_ptr, this, &ViceMonitorPreview::requestFullSync));
    };
    bind(&State::fileLoaded);
    bind(&State::charsetUpdated);
    bind(&State::bytesUpdated);
    bind(&State::tileUpdated);
    bind(&State::colorPropertiesUpdated);
    bind(&State::charColorUpdated);
    bind(&State::characterModeChanged);
    bind(&State::tilePropertiesUpdated);
    bind(&State::tileCompositionUpdated);
    bind(&State::mapContentUpdated);
    bind(&State::mapSizeUpdated);
    bind(&State::mapIndexUpdated);

    if (isConnected()) {
        requestFullSync();
    }
}

void ViceMonitorPreview::connectPreview(const QString& host, quint16 port)
{
    disconnectPreview();
    const QString target_host = host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : host.trimmed();
    _connectTimer.start();
    _socket->connectToHost(target_host, port);
}

void ViceMonitorPreview::disconnectPreview()
{
    _connectTimer.stop();
    _syncDebounceTimer.stop();
    _syncPending = false;
    if (_socket->state() != QAbstractSocket::UnconnectedState) {
        _socket->abort();
    }
}

bool ViceMonitorPreview::isConnected() const
{
    return _socket->state() == QAbstractSocket::ConnectedState;
}

bool ViceMonitorPreview::isConnecting() const
{
    return _socket->state() == QAbstractSocket::HostLookupState
        || _socket->state() == QAbstractSocket::ConnectingState;
}

QByteArray ViceMonitorPreview::makeMemorySetPacket(
    uint16_t start_addr,
    const QByteArray& data,
    bool side_effects,
    uint32_t request_id)
{
    if (data.isEmpty()) {
        return { };
    }
    const uint32_t clamped_len = std::min<uint32_t>(
        static_cast<uint32_t>(data.size()),
        static_cast<uint32_t>(0x10000U - static_cast<uint32_t>(start_addr)));
    const uint16_t end_addr = static_cast<uint16_t>(start_addr + clamped_len - 1U);

    // Body: [side_effects:1][start:2][end:2][memspace:1][bank_id:2][data:N]
    const uint32_t body_len = 8U + clamped_len;
    QByteArray frame;
    frame.reserve(static_cast<qsizetype>(11U + body_len));
    frame.append(static_cast<char>(kStxByte));
    frame.append(static_cast<char>(kApiVersion));
    AppendUint32LE(&frame, body_len);
    AppendUint32LE(&frame, request_id);
    frame.append(static_cast<char>(kCmdMemorySet));

    frame.append(static_cast<char>(side_effects ? 1U : 0U));
    AppendUint16LE(&frame, start_addr);
    AppendUint16LE(&frame, end_addr);
    frame.append(static_cast<char>(0U)); // memspace 0 = main C64 memory
    AppendUint16LE(&frame, 0U); // bank 0 = default CPU view
    frame.append(data.constData(), static_cast<qsizetype>(clamped_len));
    return frame;
}

std::vector<QByteArray> ViceMonitorPreview::buildFullSyncPackets(
    const State& state,
    uint32_t* next_request_id)
{
    uint32_t local_req_id = 1U;
    uint32_t& req_id = (next_request_id != nullptr) ? *next_request_id : local_req_id;

    std::vector<QByteArray> packets;
    packets.reserve(8U);

    const bool is_bitmap = state.isBitmapMode();
    const bool is_mc = (state.characterMode() == State::CHARACTER_MODE_MULTICOLOR)
        || (state.characterMode() == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_ecm = state.isExtendedColorMode();

    // 1. VIC-II Mode registers: $D011 (BMM/ECM), $D016 (MCM), $D018 (Screen $0400 + Charset $3000 / Bitmap $2000).
    const uint8_t d011 = is_bitmap ? 0x3BU : (is_ecm ? 0x5BU : 0x1BU);
    const uint8_t d016 = is_mc ? 0x18U : 0x08U;
    const uint8_t d018 = is_bitmap ? 0x18U : 0x1CU;
    packets.push_back(makeMemorySetPacket(0xD011U, QByteArray(1, static_cast<char>(d011)), true, req_id++));
    packets.push_back(makeMemorySetPacket(0xD016U, QByteArray(1, static_cast<char>(d016)), true, req_id++));
    packets.push_back(makeMemorySetPacket(0xD018U, QByteArray(1, static_cast<char>(d018)), true, req_id++));

    // 2. VIC-II Color registers: $D020 (border) + $D021..$D024.
    QByteArray vic_colors(5, '\0');
    const uint8_t bg0 = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND));
    vic_colors[0] = static_cast<char>(bg0);
    vic_colors[1] = static_cast<char>(bg0);
    vic_colors[2] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)));
    vic_colors[3] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)));
    vic_colors[4] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND3)));
    packets.push_back(makeMemorySetPacket(0xD020U, vic_colors, true, req_id++));

    // 3. Build 40x25 active map Screen RAM ($0400), Color RAM ($D800), and Charset ($3000) or Bitmap ($2000).
    QByteArray screen_ram(1000, static_cast<char>(is_bitmap ? State::kDefaultScreenColor : 0x20U));
    QByteArray color_ram(1000, static_cast<char>(State::TILE_COLORS_DEFAULT));
    QByteArray bitmap_ram(is_bitmap ? 8000 : 0, '\0');

    const QSize map_size = state.getMapSize();
    const State::TileProperties tile_props = state.tileProperties();
    const int tw = std::max(1, tile_props.size.width());
    const int th = std::max(1, tile_props.size.height());
    const State::CharsetBuffer& charset = state.charset();
    const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();

    for (int cy = 0; cy < 25; ++cy) {
        for (int cx = 0; cx < 40; ++cx) {
            const int cell_idx = cy * 40 + cx;
            const int tx = cx / tw;
            const int ty = cy / th;
            const int sx = cx % tw;
            const int sy = cy % th;
            if (tx >= map_size.width() || ty >= map_size.height()) {
                continue;
            }
            const QPoint map_coord(tx, ty);
            const int tile_idx = state.getTileIndexFromMap(map_coord);
            const int char_idx = state.getTileCharIndex(tile_idx, sx, sy);

            if (is_bitmap) {
                if (char_idx >= 0 && static_cast<size_t>(char_idx) * 8U + 8U <= charset.size()) {
                    std::copy_n(
                        reinterpret_cast<const char*>(charset.data() + static_cast<size_t>(char_idx) * 8U),
                        8U,
                        bitmap_ram.data() + cell_idx * 8);
                }
                uint8_t sc = State::kDefaultScreenColor;
                uint8_t cr = State::TILE_COLORS_DEFAULT;
                if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    sc = static_cast<uint8_t>(state.getScreenColorFromMap(map_coord));
                    cr = MaskNibble(state.getColorFromMap(map_coord));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_idx >= 0) {
                    sc = state.getScreenColorForChar(char_idx);
                    cr = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_idx));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
                    sc = state.getScreenColorForTile(tile_idx);
                    cr = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                } else {
                    const uint8_t hi = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
                    const uint8_t lo = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
                    sc = static_cast<uint8_t>((hi << 4U) | lo);
                    cr = MaskNibble(state.getGlobalColorForPen(State::PEN_FOREGROUND));
                }
                screen_ram[cell_idx] = static_cast<char>(sc);
                color_ram[cell_idx] = static_cast<char>(cr);
            } else {
                const uint8_t raw_screen_code = (char_idx >= 0) ? static_cast<uint8_t>(char_idx & 0xFF) : 0x20U;
                screen_ram[cell_idx] = static_cast<char>(raw_screen_code);
                uint8_t fg = State::TILE_COLORS_DEFAULT;
                if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    fg = MaskNibble(state.getColorFromMap(map_coord));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_idx >= 0) {
                    fg = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_idx));
                } else {
                    fg = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                }
                color_ram[cell_idx] = static_cast<char>(fg);
            }
        }
    }

    if (is_bitmap) {
        packets.push_back(makeMemorySetPacket(0x2000U, bitmap_ram, false, req_id++));
    } else {
        const size_t cs_bytes = std::min<size_t>(charset.size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
        QByteArray cs_payload(reinterpret_cast<const char*>(charset.data()), static_cast<qsizetype>(cs_bytes));
        packets.push_back(makeMemorySetPacket(0x3000U, cs_payload, false, req_id++));
    }
    packets.push_back(makeMemorySetPacket(0x0400U, screen_ram, false, req_id++));
    packets.push_back(makeMemorySetPacket(0xD800U, color_ram, true, req_id++));

    return packets;
}

void ViceMonitorPreview::requestFullSync()
{
    if (!isConnected() || _activeState == nullptr) {
        return;
    }
    _syncPending = true;
    if (!_syncDebounceTimer.isActive()) {
        _syncDebounceTimer.start();
    }
}

void ViceMonitorPreview::onConnected()
{
    _connectTimer.stop();
    emit previewConnected();
    if (_activeState != nullptr) {
        flushFullSync();
    }
}

void ViceMonitorPreview::onDisconnected()
{
    _connectTimer.stop();
    _syncDebounceTimer.stop();
    _syncPending = false;
    emit previewDisconnected();
}

void ViceMonitorPreview::onReadyRead()
{
    // Drain VICE Binary Monitor ACK responses so socket buffers never fill up.
    (void)_socket->readAll();
}

void ViceMonitorPreview::onSocketError(QAbstractSocket::SocketError socket_error)
{
    Q_UNUSED(socket_error)
    _connectTimer.stop();
    _syncDebounceTimer.stop();
    _syncPending = false;
    emit previewError(_socket->errorString());
}

void ViceMonitorPreview::onConnectTimeout()
{
    disconnectPreview();
    emit previewError(tr("Timed out connecting to VICE Binary Monitor"));
}

void ViceMonitorPreview::flushFullSync()
{
    _syncPending = false;
    if (!isConnected() || _activeState == nullptr) {
        return;
    }
    const std::vector<QByteArray> frames = buildFullSyncPackets(*_activeState, &_nextRequestId);
    for (const QByteArray& frame : frames) {
        if (!frame.isEmpty()) {
            _socket->write(frame);
        }
    }
    _socket->flush();
}

void ViceMonitorPreview::detachStateConnections()
{
    for (const QMetaObject::Connection& conn : _stateConnections) {
        QObject::disconnect(conn);
    }
    _stateConnections.clear();
}
