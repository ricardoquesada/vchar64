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
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <QAbstractSocket>
#include <QByteArray>
#include <QMetaObject>
#include <QObject>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>
#include <QtGlobal>
#include <QtTypes>

#include "state.h"

namespace {

// Masks `value` down to a 4-bit C64 color nibble (0..15).
[[nodiscard]] constexpr uint8_t MaskNibble(int value) noexcept
{
    return static_cast<uint8_t>(static_cast<unsigned int>(value) & 0x0FU);
}

// Appends `value` to `*out` in little-endian byte order.
void AppendUint16LE(QByteArray* out, uint16_t value)
{
    std::array<uint8_t, 2> bytes { };
    qToLittleEndian<quint16>(value, bytes.data());
    out->append(reinterpret_cast<const char*>(bytes.data()), 2);
}

// Appends `value` to `*out` in little-endian byte order.
void AppendUint32LE(QByteArray* out, uint32_t value)
{
    std::array<uint8_t, 4> bytes { };
    qToLittleEndian<quint32>(value, bytes.data());
    out->append(reinterpret_cast<const char*>(bytes.data()), 4);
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

    const auto connect_state_signal = [this](auto signal_ptr) {
        _stateConnections.push_back(connect(_activeState, signal_ptr, this, &ViceMonitorPreview::requestFullSync));
    };
    connect_state_signal(&State::fileLoaded);
    connect_state_signal(&State::charsetUpdated);
    connect_state_signal(&State::bytesUpdated);
    connect_state_signal(&State::tileUpdated);
    connect_state_signal(&State::colorPropertiesUpdated);
    connect_state_signal(&State::charColorUpdated);
    connect_state_signal(&State::characterModeChanged);
    connect_state_signal(&State::tilePropertiesUpdated);
    connect_state_signal(&State::tileCompositionUpdated);
    connect_state_signal(&State::mapContentUpdated);
    connect_state_signal(&State::mapSizeUpdated);
    connect_state_signal(&State::mapIndexUpdated);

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
    uint16_t start_address,
    const QByteArray& data,
    bool side_effects,
    uint32_t request_id)
{
    if (data.isEmpty()) {
        return { };
    }
    const uint32_t clamped_length = std::min<uint32_t>(
        static_cast<uint32_t>(data.size()),
        static_cast<uint32_t>(0x10000U - static_cast<uint32_t>(start_address)));
    const uint16_t end_address = static_cast<uint16_t>(start_address + clamped_length - 1U);

    // Body: [side_effects:1][start:2][end:2][memspace:1][bank_id:2][data:N].
    const uint32_t body_length = 8U + clamped_length;
    QByteArray frame;
    frame.reserve(static_cast<qsizetype>(11U + body_length));
    frame.append(static_cast<char>(kStxByte));
    frame.append(static_cast<char>(kApiVersion));
    AppendUint32LE(&frame, body_length);
    AppendUint32LE(&frame, request_id);
    frame.append(static_cast<char>(kCmdMemorySet));

    frame.append(static_cast<char>(side_effects ? 1U : 0U));
    AppendUint16LE(&frame, start_address);
    AppendUint16LE(&frame, end_address);
    frame.append(static_cast<char>(0U)); // Memspace 0 selects main C64 memory.
    AppendUint16LE(&frame, 0U); // Bank 0 selects the default CPU view.
    frame.append(data.constData(), static_cast<qsizetype>(clamped_length));
    return frame;
}

std::vector<QByteArray> ViceMonitorPreview::buildFullSyncPackets(
    const State& state,
    uint32_t* next_request_id)
{
    uint32_t local_request_id = 1U;
    uint32_t& request_id = (next_request_id != nullptr) ? *next_request_id : local_request_id;

    std::vector<QByteArray> packets;
    packets.reserve(8U);

    const bool is_bitmap = state.isBitmapMode();
    const bool is_multicolor = (state.characterMode() == State::CHARACTER_MODE_MULTICOLOR)
        || (state.characterMode() == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_ecm = state.isExtendedColorMode();

    // 1. VIC-II Mode registers: $D011 (BMM/ECM), $D016 (MCM), $D018 (Screen $0400 + Charset $3000 / Bitmap $2000).
    const uint8_t d011 = is_bitmap ? 0x3BU : (is_ecm ? 0x5BU : 0x1BU);
    const uint8_t d016 = is_multicolor ? 0x18U : 0x08U;
    const uint8_t d018 = is_bitmap ? 0x18U : 0x1CU;
    packets.push_back(makeMemorySetPacket(0xD011U, QByteArray(1, static_cast<char>(d011)), true, request_id++));
    packets.push_back(makeMemorySetPacket(0xD016U, QByteArray(1, static_cast<char>(d016)), true, request_id++));
    packets.push_back(makeMemorySetPacket(0xD018U, QByteArray(1, static_cast<char>(d018)), true, request_id++));

    // 2. VIC-II Color registers: $D020 (border) + $D021..$D024.
    QByteArray vic_colors(5, '\0');
    const uint8_t background_color = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND));
    vic_colors[0] = static_cast<char>(background_color);
    vic_colors[1] = static_cast<char>(background_color);
    vic_colors[2] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)));
    vic_colors[3] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)));
    vic_colors[4] = static_cast<char>(MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND3)));
    packets.push_back(makeMemorySetPacket(0xD020U, vic_colors, true, request_id++));

    // 3. Build 40x25 active map Screen RAM ($0400), Color RAM ($D800), and Charset ($3000) or Bitmap ($2000).
    QByteArray screen_ram(1000, static_cast<char>(is_bitmap ? State::kDefaultScreenColor : 0x20U));
    QByteArray color_ram(1000, static_cast<char>(State::TILE_COLORS_DEFAULT));
    QByteArray bitmap_ram(is_bitmap ? 8000 : 0, '\0');

    const QSize map_size = state.getMapSize();
    const State::TileProperties tile_properties = state.tileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());
    const State::CharsetBuffer& charset = state.charset();
    const State::ForegroundColorMode foreground_mode = state.getForegroundColorMode();

    for (int char_y = 0; char_y < 25; ++char_y) {
        for (int char_x = 0; char_x < 40; ++char_x) {
            const int cell_index = char_y * 40 + char_x;
            const int tile_x = char_x / tile_width;
            const int tile_y = char_y / tile_height;
            const int sub_x = char_x % tile_width;
            const int sub_y = char_y % tile_height;
            if (tile_x >= map_size.width() || tile_y >= map_size.height()) {
                continue;
            }
            const QPoint map_coord(tile_x, tile_y);
            const int tile_index = state.getTileIndexFromMap(map_coord);
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);

            if (is_bitmap) {
                if (char_index >= 0 && static_cast<size_t>(char_index) * 8U + 8U <= charset.size()) {
                    std::copy_n(
                        reinterpret_cast<const char*>(charset.data() + static_cast<size_t>(char_index) * 8U),
                        8U,
                        bitmap_ram.data() + cell_index * 8);
                }
                uint8_t screen_color = State::kDefaultScreenColor;
                uint8_t color_ram_value = State::TILE_COLORS_DEFAULT;
                if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    screen_color = static_cast<uint8_t>(state.getScreenColorFromMap(map_coord));
                    color_ram_value = MaskNibble(state.getColorFromMap(map_coord));
                } else if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_index >= 0) {
                    screen_color = state.getScreenColorForChar(char_index);
                    color_ram_value = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_index));
                } else if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
                    screen_color = state.getScreenColorForTile(tile_index);
                    color_ram_value = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_index));
                } else {
                    const uint8_t high_nibble = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
                    const uint8_t low_nibble = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
                    screen_color = static_cast<uint8_t>((high_nibble << 4U) | low_nibble);
                    color_ram_value = MaskNibble(state.getGlobalColorForPen(State::PEN_FOREGROUND));
                }
                screen_ram[cell_index] = static_cast<char>(screen_color);
                color_ram[cell_index] = static_cast<char>(color_ram_value);
            } else {
                const uint8_t raw_screen_code = (char_index >= 0) ? static_cast<uint8_t>(char_index & 0xFF) : 0x20U;
                screen_ram[cell_index] = static_cast<char>(raw_screen_code);
                uint8_t foreground_color = State::TILE_COLORS_DEFAULT;
                if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    foreground_color = MaskNibble(state.getColorFromMap(map_coord));
                } else if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_index >= 0) {
                    foreground_color = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_index));
                } else {
                    foreground_color = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_index));
                }
                color_ram[cell_index] = static_cast<char>(foreground_color);
            }
        }
    }

    if (is_bitmap) {
        packets.push_back(makeMemorySetPacket(0x2000U, bitmap_ram, false, request_id++));
    } else {
        const size_t charset_bytes = std::min<size_t>(charset.size(), static_cast<size_t>(State::CHAR_BUFFER_SIZE));
        QByteArray charset_payload(reinterpret_cast<const char*>(charset.data()), static_cast<qsizetype>(charset_bytes));
        packets.push_back(makeMemorySetPacket(0x3000U, charset_payload, false, request_id++));
    }
    packets.push_back(makeMemorySetPacket(0x0400U, screen_ram, false, request_id++));
    packets.push_back(makeMemorySetPacket(0xD800U, color_ram, true, request_id++));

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
    static_cast<void>(_socket->readAll());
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
    for (const QMetaObject::Connection& connection : _stateConnections) {
        QObject::disconnect(connection);
    }
    _stateConnections.clear();
}
