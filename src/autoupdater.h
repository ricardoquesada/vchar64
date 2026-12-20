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

#include <functional>
#include <memory>

#include <QByteArray>
#include <QByteArrayView>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QThread>
#include <QUrl>

QT_BEGIN_NAMESPACE
class QNetworkAccessManager;
QT_END_NAMESPACE

// Sanitized, HTTPS-validated GitHub release metadata emitted by `AutoUpdater`.
struct UpdateInfo {
    QString version;
    QString releaseName;
    QString publishedAt;
    QString plainTextChanges;
    QUrl httpsDownloadUrl;

    [[nodiscard]] bool operator==(const UpdateInfo& other) const noexcept = default;
};

Q_DECLARE_METATYPE(UpdateInfo)

// Headless asynchronous HTTPS GitHub Releases update checker (`vchar64_net`).
//
// Queries the GitHub Releases API asynchronously without blocking the UI
// thread, enforces HTTPS-only request and release URLs
// (`QNetworkRequest::NoLessSafeRedirectPolicy`), a 10-second transfer timeout,
// a 256 KiB streaming response cap, and HTML/Markdown-to-plaintext release
// notes sanitization with zero `Qt6::Widgets` or `QSettings` dependencies.
class AutoUpdater : public QObject {
    Q_OBJECT

public:
    // Canonical GitHub REST API endpoint returning the latest published release.
    static constexpr const char* kDefaultReleaseApiUrl = "https://api.github.com/repos/ricardoquesada/vchar64/releases/latest";
    // Hard streaming response cap (256 KiB) preventing memory exhaustion while
    // accommodating GitHub Releases JSON payloads with multiple platform assets.
    static constexpr qsizetype kMaxResponseBytes = 256 * 1024;
    // Default transfer timeout (10,000 ms) applied to both `QNetworkRequest`
    // and the background worker's inactivity timer.
    static constexpr int kDefaultTransferTimeoutMs = 10000;
    // Maximum HTTPS-to-HTTPS redirect hops (3) permitted per check.
    static constexpr int kMaxRedirects = 3;

    static AutoUpdater& getInstance();
    // Destroys the singleton instance before QCoreApplication teardown.
    static void deleteInstance();

    explicit AutoUpdater(QObject* parent = nullptr);
    ~AutoUpdater() override;

    AutoUpdater(const AutoUpdater&) = delete;
    AutoUpdater& operator=(const AutoUpdater&) = delete;

    // Factory creating the `QNetworkAccessManager` inside the background
    // worker thread (overridable by offline tests to exercise `NetworkWorker`
    // without live internet traffic).
    using NetworkAccessManagerFactory = std::function<std::unique_ptr<QNetworkAccessManager>(QObject*)>;

    void setCurrentVersion(const QString& version);
    // Overrides the transfer/inactivity timeout in milliseconds (clamped to
    // >= 1 ms; for deterministic offline timeout tests).
    void setTransferTimeoutMs(int timeoutMs) noexcept;
    // Installs a custom `QNetworkAccessManager` factory used on the worker
    // thread for subsequent requests (must be called before `checkUpdate()`).
    void setNetworkAccessManagerFactory(NetworkAccessManagerFactory factory);

    [[nodiscard]] bool isInProgress() const noexcept { return _inProgress; }
    [[nodiscard]] qsizetype bufferedResponseBytes() const noexcept { return _rawResponse.size(); }
    // Returns the dedicated background network thread once lazily started, or
    // `nullptr` before the first HTTPS request is dispatched.
    [[nodiscard]] const QThread* workerThread() const noexcept { return _workerThread; }

    // Starts a non-blocking asynchronous HTTPS update check against
    // `kDefaultReleaseApiUrl`.
    void checkUpdate();
    // Starts a non-blocking asynchronous HTTPS update check against
    // `requestedUrl` (rejects non-HTTPS immediately).
    void checkUpdate(const QUrl& requestedUrl);

    // Resets streaming accumulators for deterministic offline chunk-ingestion
    // tests.
    void beginStreamingCheck() noexcept;
    // Appends `chunk` while enforcing `kMaxResponseBytes`; aborts and returns
    // `false` on overflow.
    bool ingestResponseChunk(QByteArrayView chunk);
    // Parses a complete UTF-8 GitHub release JSON payload, validates semantic
    // version and HTTPS release URL, and emits results.
    void processReleasePayload(const QByteArray& utf8Json);

    // Verifies `url.isValid()`, non-relative URI, `"https"` scheme, and
    // non-empty host.
    [[nodiscard]] static bool isStrictHttpsUrl(const QUrl& url) noexcept;
    // Converts untrusted GitHub release notes (Markdown and/or HTML) into clean
    // plain text so UI views never execute rich-text tags or external fetches.
    [[nodiscard]] static QString sanitizeReleaseNotesToPlainText(const QString& rawNotes);

signals:
    void updateAvailable(const UpdateInfo& info);
    void upToDate();
    void checkFailed(const QString& reason);
    void updateCheckFinished();

private:
    class NetworkWorker;
    struct WorkerResult;

    void ensureWorkerStarted();
    void handleWorkerResult(const WorkerResult& result);
    void failCheck(const QString& reason);

    static AutoUpdater* _instance;

    QString _currentVersion;
    int _transferTimeoutMs = kDefaultTransferTimeoutMs;
    NetworkAccessManagerFactory _qnamFactory;

    QThread* _workerThread = nullptr;
    NetworkWorker* _worker = nullptr;

    QByteArray _rawResponse;
    bool _oversizeAborted = false;
    bool _inProgress = false;
};

#endif // VCHAR64_AUTOUPDATER_H_
