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
 * @file vicemonitorpreview.h
 * @brief Asynchronous VICE Binary Monitor (`-binarymonitor`, TCP port 6502) live-preview client (`vchar64_net`).
 *
 * Streams live VIC-II registers (`$D011`/`$D016`/`$D018`/`$D020`–`$D024`), Screen RAM
 * (`$0400`), Color RAM (`$D800`), Charset RAM (`$3000`), and Bitmap RAM (`$2000`) directly
 * into a running VICE emulator with zero C64-side server code across all 5 VIC-II modes.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <QAbstractSocket>
#include <QByteArray>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include "state.h"

QT_BEGIN_NAMESPACE
class QTcpSocket;
QT_END_NAMESPACE

/**
 * @brief Asynchronous TCP live-preview client speaking VICE Binary Monitor Protocol v2.
 */
class ViceMonitorPreview : public QObject {
    Q_OBJECT

public:
    static constexpr quint16 kDefaultPort = 6502U;
    static constexpr uint8_t kStxByte = 0x02U;
    static constexpr uint8_t kApiVersion = 0x02U;
    static constexpr uint8_t kCmdMemorySet = 0x02U;
    static constexpr int kConnectTimeoutMs = 5000;
    static constexpr int kDebounceMs = 30;

    static ViceMonitorPreview* getInstance();
    static void deleteInstance();

    explicit ViceMonitorPreview(QObject* parent = nullptr);
    ~ViceMonitorPreview() override;

    void setActiveState(const State* state);
    [[nodiscard]] const State* activeState() const noexcept { return _activeState; }

    void connectPreview(const QString& host = QStringLiteral("127.0.0.1"), quint16 port = kDefaultPort);
    void disconnectPreview();
    [[nodiscard]] bool isConnected() const;
    [[nodiscard]] bool isConnecting() const;

    /**
     * @brief Builds a single VICE Binary Monitor v2 `CMD_MEMORY_SET (0x02)` frame writing
     *        `data` to `[startAddr, startAddr + data.size() - 1]` in C64 main memory.
     */
    [[nodiscard]] static QByteArray makeMemorySetPacket(
        uint16_t startAddr,
        const QByteArray& data,
        bool sideEffects,
        uint32_t requestId);

    /**
     * @brief Builds the complete ordered list of VICE Binary Monitor `CMD_MEMORY_SET` frames
     *        needed to display `state`'s active 40x25 viewport in any of the 5 VIC-II modes.
     */
    [[nodiscard]] static std::vector<QByteArray> buildFullSyncPackets(
        const State& state,
        uint32_t* nextRequestId = nullptr);

signals:
    void previewConnected();
    void previewDisconnected();
    void previewError(const QString& message);

public slots:
    void requestFullSync();

private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onSocketError(QAbstractSocket::SocketError socketError);
    void onConnectTimeout();
    void flushFullSync();

private:
    void detachStateConnections();

    static ViceMonitorPreview* _instance;

    std::unique_ptr<QTcpSocket> _socket;
    QTimer _connectTimer;
    QTimer _syncDebounceTimer;
    const State* _activeState = nullptr;
    std::vector<QMetaObject::Connection> _stateConnections;
    uint32_t _nextRequestId = 1U;
    bool _syncPending = false;
};
