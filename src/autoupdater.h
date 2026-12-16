/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

#ifndef VCHAR64_AUTOUPDATER_H_
#define VCHAR64_AUTOUPDATER_H_

// Headless HTTPS release-update checker and manifest sanitizer (`vchar64_net`).

#include <QByteArray>
#include <QByteArrayView>
#include <QMetaType>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

class QNetworkReply;

// Sanitized, HTTPS-validated release update metadata emitted by `AutoUpdater`.
struct UpdateInfo {
    QString version;
    QString plainTextChanges;
    QUrl httpsDownloadUrl;

    [[nodiscard]] bool operator==(const UpdateInfo& other) const noexcept = default;
};

Q_DECLARE_METATYPE(UpdateInfo)

// Headless HTTPS release-manifest checker (`vchar64_net`).
//
// Enforces HTTPS-only request and download URLs
// (`QNetworkRequest::NoLessSafeRedirectPolicy`), a 10-second transfer timeout,
// a 64 KiB streaming response cap, and HTML-to-plaintext changelog
// sanitization with zero `Qt6::Widgets` or `QSettings` dependencies.
class AutoUpdater : public QObject {
    Q_OBJECT

public:
    // Canonical HTTPS endpoint hosting the `stable_version:` / `stable_url:` /
    // `changes:` manifest.
    static constexpr const char* kDefaultManifestUrl = "https://ricardoquesada.github.io/vchar64/LATEST_VERSION.txt";
    // Hard streaming response cap (64 KiB) preventing memory exhaustion from
    // rogue servers.
    static constexpr qsizetype kMaxResponseBytes = 64 * 1024;
    // Default transfer timeout (10,000 ms) applied to both `QNetworkRequest`
    // and `_timeoutTimer`.
    static constexpr int kDefaultTransferTimeoutMs = 10000;
    // Maximum HTTPS-to-HTTPS redirect hops (3) permitted per check.
    static constexpr int kMaxRedirects = 3;

    static AutoUpdater& getInstance();

    explicit AutoUpdater(QObject* parent = nullptr);
    ~AutoUpdater() override;

    AutoUpdater(const AutoUpdater&) = delete;
    AutoUpdater& operator=(const AutoUpdater&) = delete;

    void setManifestUrl(const QUrl& url);
    [[nodiscard]] QUrl manifestUrl() const { return _url; }

    void setCurrentVersion(const QString& version);
    [[nodiscard]] QString currentVersion() const { return _currentVersion; }

    void setTransferTimeoutMs(int timeoutMs) noexcept;
    [[nodiscard]] int transferTimeoutMs() const noexcept { return _transferTimeoutMs; }

    [[nodiscard]] bool isInProgress() const noexcept { return _inProgress; }
    [[nodiscard]] qsizetype bufferedResponseBytes() const noexcept { return _rawResponse.size(); }

    // Starts an asynchronous HTTPS update check against `manifestUrl()`.
    void checkUpdate();
    // Starts an asynchronous HTTPS update check against `requestedUrl` (rejects
    // non-HTTPS immediately).
    void checkUpdate(const QUrl& requestedUrl);
    // Aborts any in-flight `QNetworkReply` safely without triggering false
    // error signals.
    void cancelDownload();

    // Resets streaming accumulators for deterministic offline chunk-ingestion
    // tests.
    void beginStreamingCheck() noexcept;
    // Appends `chunk` while enforcing `kMaxResponseBytes`; aborts and returns
    // `false` on overflow.
    bool ingestResponseChunk(QByteArrayView chunk);
    // Parses a complete UTF-8 manifest, validates semantic version and HTTPS
    // download URL, and emits results.
    void processManifestPayload(const QByteArray& utf8Manifest);

    // Verifies `url.isValid()`, non-relative URI, `"https"` scheme, and
    // non-empty host.
    [[nodiscard]] static bool isStrictHttpsUrl(const QUrl& url) noexcept;
    // Converts untrusted HTML changelog markup into plain text so UI views
    // never execute rich-text tags.
    [[nodiscard]] static QString sanitizeChangelogHtmlToPlainText(const QString& rawChanges);

signals:
    void updateAvailable(const UpdateInfo& info);
    void upToDate();
    void checkFailed(const QString& reason);
    void updateCheckFinished();

private slots:
    void httpFinished();
    void httpReadyRead();
    void onTransferTimeout();

private:
    void startRequest(const QUrl& requestedUrl);
    void failCheck(const QString& reason);

    QUrl _url;
    QString _currentVersion;
    int _transferTimeoutMs = kDefaultTransferTimeoutMs;

    QNetworkAccessManager _qnam;
    QNetworkReply* _reply = nullptr;
    QTimer _timeoutTimer;

    QByteArray _rawResponse;
    bool _httpRequestAborted = false;
    bool _oversizeAborted = false;
    bool _timedOut = false;
    bool _inProgress = false;
};

#endif // VCHAR64_AUTOUPDATER_H_
