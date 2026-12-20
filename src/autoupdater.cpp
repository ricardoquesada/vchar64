/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#include "autoupdater.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include <QByteArray>
#include <QByteArrayView>
#include <QCoreApplication>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLatin1Char>
#include <QLatin1String>
#include <QMetaObject>
#include <QMetaType>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVersionNumber>

namespace {

// Strips a leading 'v'/'V' prefix from a Git tag or version string.
[[nodiscard]] QString StripLeadingVersionPrefix(const QString& raw_version)
{
    QString trimmed = raw_version.trimmed();
    if (trimmed.size() >= 2 && (trimmed.startsWith(QLatin1Char('v')) || trimmed.startsWith(QLatin1Char('V')))) {
        trimmed.remove(0, 1);
    }
    return trimmed;
}

// Parses `raw_version` into a numeric `QVersionNumber` and reports whether a
// SemVer pre-release suffix (such as `-beta.1` or `-rc.2`) follows the core
// version. Returns a null `QVersionNumber` when the tag is invalid.
[[nodiscard]] QVersionNumber ParseSemanticVersion(
    const QString& raw_version,
    QString* normalized_out,
    bool* is_prerelease_suffix_out)
{
    const QString stripped = StripLeadingVersionPrefix(raw_version);
    if (stripped.isEmpty()) {
        return { };
    }

    qsizetype suffix_index = 0;
    const QVersionNumber parsed = QVersionNumber::fromString(stripped, &suffix_index);
    if (parsed.isNull()) {
        return { };
    }

    const QString suffix = stripped.mid(suffix_index).trimmed();
    const bool has_prerelease_suffix = suffix.startsWith(QLatin1Char('-'));
    if (!suffix.isEmpty() && !has_prerelease_suffix && !suffix.startsWith(QLatin1Char('+'))) {
        return { };
    }

    if (normalized_out != nullptr) {
        *normalized_out = stripped.left(suffix_index);
    }
    if (is_prerelease_suffix_out != nullptr) {
        *is_prerelease_suffix_out = has_prerelease_suffix;
    }
    return parsed;
}

} // namespace

struct AutoUpdater::WorkerResult {
    enum class Status {
        kPayload,
        kUpToDate,
        kTimedOut,
        kOversize,
        kRateLimited,
        kNonHttpsRedirect,
        kNetworkError,
    };

    Status status = Status::kNetworkError;
    QByteArray payload;
    QString error_string;
};

// Background-thread worker owning `QNetworkAccessManager`, `QNetworkReply`, and
// the inactivity `QTimer`. Moving all network object creation and `get()` calls
// off the GUI thread prevents macOS system proxy/PAC lookups and Keychain/TLS
// initialization from stalling the UI.
class AutoUpdater::NetworkWorker : public QObject {
public:
    explicit NetworkWorker(AutoUpdater* owner)
        : QObject(nullptr)
        , _owner(owner)
    {
    }

    ~NetworkWorker() override
    {
        shutdown();
    }

    NetworkWorker(const NetworkWorker&) = delete;
    NetworkWorker& operator=(const NetworkWorker&) = delete;

    // Signals the worker from the owning thread that teardown has begun so
    // pending callbacks skip work and never post back after shutdown starts.
    void requestShutdown() noexcept
    {
        _shuttingDown.store(true, std::memory_order_release);
    }

    // Executes an HTTPS GET on the worker thread.
    void startRequest(
        const QUrl& requested_url,
        const QString& app_version,
        int transfer_timeout_ms,
        const AutoUpdater::NetworkAccessManagerFactory& qnam_factory)
    {
        if (_shuttingDown.load(std::memory_order_acquire)) {
            return;
        }

        if (!_qnam) {
            _qnam = qnam_factory
                ? qnam_factory(this)
                : std::make_unique<QNetworkAccessManager>(this);
        }
        if (!_timeoutTimer) {
            _timeoutTimer = std::make_unique<QTimer>(this);
            _timeoutTimer->setSingleShot(true);
            connect(_timeoutTimer.get(), &QTimer::timeout, this, [this]() {
                onTransferTimeout();
            });
        }

        abortActiveReply();
        _rawResponse.clear();
        _oversizeAborted = false;
        _timedOut = false;
        _transferTimeoutMs = std::max(1, transfer_timeout_ms);

        QNetworkRequest request(requested_url);
        request.setHeader(
            QNetworkRequest::UserAgentHeader,
            QStringLiteral("VChar64/%1").arg(app_version));
        request.setRawHeader(
            QByteArrayLiteral("Accept"),
            QByteArrayLiteral("application/vnd.github+json"));
        request.setRawHeader(
            QByteArrayLiteral("X-GitHub-Api-Version"),
            QByteArrayLiteral("2022-11-28"));
        request.setAttribute(
            QNetworkRequest::RedirectPolicyAttribute,
            QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(
            QNetworkRequest::CacheLoadControlAttribute,
            QNetworkRequest::AlwaysNetwork);
        request.setMaximumRedirectsAllowed(AutoUpdater::kMaxRedirects);
        request.setTransferTimeout(_transferTimeoutMs);

        _reply = _qnam->get(request);
        _reply->setReadBufferSize(static_cast<qint64>(AutoUpdater::kMaxResponseBytes) + 1);
        connect(_reply, &QIODevice::readyRead, this, [this]() {
            onReadyRead();
        });
        connect(_reply, &QNetworkReply::finished, this, [this]() {
            onFinished();
        });

        _timeoutTimer->start(_transferTimeoutMs);
    }

    // Tears down all network objects on the worker thread before thread exit.
    void shutdown()
    {
        _shuttingDown.store(true, std::memory_order_release);
        if (_timeoutTimer) {
            _timeoutTimer->stop();
        }
        abortActiveReply();
        _rawResponse.clear();
        _timeoutTimer.reset();
        _qnam.reset();
    }

private:
    void abortActiveReply()
    {
        if (_reply != nullptr) {
            // Detach signals BEFORE calling `abort()` because
            // `QNetworkReply::abort()` can synchronously emit `finished()`.
            QNetworkReply* const active_reply = _reply;
            _reply = nullptr;
            active_reply->disconnect(this);
            active_reply->abort();
            active_reply->deleteLater();
        }
    }

    bool appendChunkBounded(QByteArrayView chunk)
    {
        if (chunk.isEmpty()) {
            return true;
        }
        if (chunk.size() > (AutoUpdater::kMaxResponseBytes - _rawResponse.size())) {
            if (_timeoutTimer) {
                _timeoutTimer->stop();
            }
            _oversizeAborted = true;
            _rawResponse.clear();
            abortActiveReply();
            deliverResult(WorkerResult { WorkerResult::Status::kOversize, { }, { } });
            return false;
        }
        _rawResponse.append(chunk.data(), chunk.size());
        return true;
    }

    void onReadyRead()
    {
        if (_shuttingDown.load(std::memory_order_acquire) || _reply == nullptr || _oversizeAborted) {
            return;
        }
        if (_timeoutTimer) {
            _timeoutTimer->start(_transferTimeoutMs);
        }
        const qint64 remaining = (static_cast<qint64>(AutoUpdater::kMaxResponseBytes) + 1)
            - static_cast<qint64>(_rawResponse.size());
        const QByteArray chunk = _reply->read(std::max<qint64>(1, remaining));
        static_cast<void>(appendChunkBounded(chunk));
    }

    void onTransferTimeout()
    {
        if (_shuttingDown.load(std::memory_order_acquire)) {
            return;
        }
        _timedOut = true;
        if (_reply != nullptr) {
            _reply->abort();
        } else {
            deliverResult(WorkerResult { WorkerResult::Status::kTimedOut, { }, { } });
        }
    }

    void onFinished()
    {
        if (_timeoutTimer) {
            _timeoutTimer->stop();
        }

        QNetworkReply* const finished_reply = _reply;
        _reply = nullptr;

        if (finished_reply == nullptr) {
            return;
        }

        if (_shuttingDown.load(std::memory_order_acquire) || _oversizeAborted) {
            _rawResponse.clear();
            finished_reply->deleteLater();
            return;
        }

        const bool was_timed_out = _timedOut;
        const int http_status = finished_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

        if (!was_timed_out && http_status == 404) {
            _rawResponse.clear();
            finished_reply->deleteLater();
            deliverResult(WorkerResult { WorkerResult::Status::kUpToDate, { }, { } });
            return;
        }

        if (was_timed_out || finished_reply->error() != QNetworkReply::NoError) {
            WorkerResult result;
            if (was_timed_out) {
                result.status = WorkerResult::Status::kTimedOut;
            } else if (http_status == 429
                || (http_status == 403
                    && finished_reply->rawHeader(QByteArrayLiteral("X-RateLimit-Remaining")) == QByteArrayLiteral("0"))) {
                result.status = WorkerResult::Status::kRateLimited;
            } else {
                result.status = WorkerResult::Status::kNetworkError;
                result.error_string = finished_reply->errorString();
            }
            _rawResponse.clear();
            finished_reply->deleteLater();
            deliverResult(std::move(result));
            return;
        }

        if (!AutoUpdater::isStrictHttpsUrl(finished_reply->url())) {
            _rawResponse.clear();
            finished_reply->deleteLater();
            deliverResult(WorkerResult { WorkerResult::Status::kNonHttpsRedirect, { }, { } });
            return;
        }

        const qint64 remaining = (static_cast<qint64>(AutoUpdater::kMaxResponseBytes) + 1)
            - static_cast<qint64>(_rawResponse.size());
        const QByteArray trailing_bytes = finished_reply->read(std::max<qint64>(1, remaining));
        finished_reply->deleteLater();

        if (!appendChunkBounded(trailing_bytes)) {
            return;
        }

        WorkerResult result;
        result.status = WorkerResult::Status::kPayload;
        result.payload = std::move(_rawResponse);
        _rawResponse.clear();
        deliverResult(std::move(result));
    }

    void deliverResult(WorkerResult result)
    {
        if (_shuttingDown.load(std::memory_order_acquire) || _owner == nullptr) {
            return;
        }
        AutoUpdater* const owner = _owner;
        QMetaObject::invokeMethod(
            owner,
            [owner, delivered = std::move(result)]() {
                owner->handleWorkerResult(delivered);
            },
            Qt::QueuedConnection);
    }

    AutoUpdater* _owner = nullptr;
    std::atomic<bool> _shuttingDown { false };
    std::unique_ptr<QNetworkAccessManager> _qnam;
    std::unique_ptr<QTimer> _timeoutTimer;
    QNetworkReply* _reply = nullptr;
    QByteArray _rawResponse;
    bool _oversizeAborted = false;
    bool _timedOut = false;
    int _transferTimeoutMs = AutoUpdater::kDefaultTransferTimeoutMs;
};

AutoUpdater* AutoUpdater::_instance = nullptr;

AutoUpdater& AutoUpdater::getInstance()
{
    if (_instance == nullptr) {
        _instance = new AutoUpdater();
        static bool post_routine_registered = false;
        if (!post_routine_registered) {
            qAddPostRoutine(&AutoUpdater::deleteInstance);
            post_routine_registered = true;
        }
    }
    return *_instance;
}

void AutoUpdater::deleteInstance()
{
    delete _instance;
    _instance = nullptr;
}

AutoUpdater::AutoUpdater(QObject* parent)
    : QObject(parent)
    , _currentVersion(QStringLiteral(VCHAR64_VERSION))
{
    qRegisterMetaType<UpdateInfo>();
}

AutoUpdater::~AutoUpdater()
{
    if (_worker != nullptr) {
        _worker->requestShutdown();
    }
    if (_workerThread != nullptr) {
        _workerThread->quit();
        _workerThread->wait();
        delete _workerThread;
        _workerThread = nullptr;
        _worker = nullptr;
    }
    if (_instance == this) {
        _instance = nullptr;
    }
}

void AutoUpdater::setCurrentVersion(const QString& version)
{
    _currentVersion = version.trimmed();
}

void AutoUpdater::setTransferTimeoutMs(int timeout_ms) noexcept
{
    _transferTimeoutMs = std::max(1, timeout_ms);
}

void AutoUpdater::setNetworkAccessManagerFactory(NetworkAccessManagerFactory factory)
{
    _qnamFactory = std::move(factory);
}

void AutoUpdater::checkUpdate()
{
    checkUpdate(QUrl(QString::fromLatin1(kDefaultReleaseApiUrl), QUrl::StrictMode));
}

void AutoUpdater::checkUpdate(const QUrl& requested_url)
{
    if (_inProgress) {
        return;
    }

    if (!isStrictHttpsUrl(requested_url)) {
        failCheck(tr("Rejected non-HTTPS update URL: %1").arg(requested_url.toString()));
        return;
    }

    beginStreamingCheck();
    ensureWorkerStarted();

    const QString app_version = _currentVersion.isEmpty()
        ? QStringLiteral(VCHAR64_VERSION)
        : _currentVersion;
    const int transfer_timeout_ms = _transferTimeoutMs;
    const NetworkAccessManagerFactory qnam_factory = _qnamFactory;
    NetworkWorker* const worker = _worker;
    QMetaObject::invokeMethod(
        worker,
        [worker, requested_url, app_version, transfer_timeout_ms, qnam_factory]() {
            worker->startRequest(requested_url, app_version, transfer_timeout_ms, qnam_factory);
        },
        Qt::QueuedConnection);
}

void AutoUpdater::beginStreamingCheck() noexcept
{
    _rawResponse.clear();
    _oversizeAborted = false;
    _inProgress = true;
}

bool AutoUpdater::ingestResponseChunk(QByteArrayView chunk)
{
    if (chunk.isEmpty()) {
        return true;
    }

    if (chunk.size() > (kMaxResponseBytes - _rawResponse.size())) {
        _oversizeAborted = true;
        _inProgress = false;
        _rawResponse.clear();
        failCheck(tr("Release response exceeded maximum allowed size of 256 KiB."));
        return false;
    }

    _rawResponse.append(chunk.data(), chunk.size());
    return true;
}

void AutoUpdater::processReleasePayload(const QByteArray& utf8_json)
{
    _inProgress = false;

    if (utf8_json.size() > kMaxResponseBytes) {
        failCheck(tr("Release response exceeded maximum allowed size of 256 KiB."));
        return;
    }

    QJsonParseError parse_error;
    const QJsonDocument document = QJsonDocument::fromJson(utf8_json, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
        failCheck(tr("Invalid JSON response from GitHub Releases."));
        return;
    }

    const QJsonObject release = document.object();
    if (release.value(QStringLiteral("draft")).toBool(false)
        || release.value(QStringLiteral("prerelease")).toBool(false)) {
        emit upToDate();
        emit updateCheckFinished();
        return;
    }

    const QString raw_tag = release.value(QStringLiteral("tag_name")).toString().trimmed();
    QString normalized_new_version;
    bool is_prerelease_tag = false;
    const QVersionNumber new_version = ParseSemanticVersion(
        raw_tag,
        &normalized_new_version,
        &is_prerelease_tag);

    QString normalized_current_version;
    const QVersionNumber current_version = ParseSemanticVersion(
        _currentVersion,
        &normalized_current_version,
        nullptr);

    if (raw_tag.isEmpty() || new_version.isNull() || current_version.isNull()) {
        failCheck(tr("Invalid or missing version tag in GitHub release response."));
        return;
    }

    if (is_prerelease_tag || new_version <= current_version) {
        emit upToDate();
        emit updateCheckFinished();
        return;
    }

    const QString raw_url = release.value(QStringLiteral("html_url")).toString().trimmed();
    const QUrl parsed_download_url(raw_url, QUrl::StrictMode);
    if (raw_url.isEmpty() || !isStrictHttpsUrl(parsed_download_url)) {
        failCheck(tr("Rejected non-HTTPS or invalid release URL."));
        return;
    }

    const QString raw_name = release.value(QStringLiteral("name")).toString().trimmed();

    UpdateInfo info;
    info.version = normalized_new_version;
    info.releaseName = raw_name.isEmpty()
        ? QStringLiteral("VChar64 v%1").arg(normalized_new_version)
        : raw_name;
    info.publishedAt = release.value(QStringLiteral("published_at")).toString().trimmed();
    info.plainTextChanges = sanitizeReleaseNotesToPlainText(
        release.value(QStringLiteral("body")).toString());
    info.httpsDownloadUrl = parsed_download_url;

    emit updateAvailable(info);
    emit updateCheckFinished();
}

bool AutoUpdater::isStrictHttpsUrl(const QUrl& url) noexcept
{
    return url.isValid()
        && !url.isRelative()
        && url.scheme().toLower() == QLatin1String("https")
        && !url.host().isEmpty();
}

QString AutoUpdater::sanitizeReleaseNotesToPlainText(const QString& raw_notes)
{
    if (raw_notes.isEmpty()) {
        return { };
    }

    QString text = raw_notes;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Strip embedded <script>...</script> and <style>...</style> blocks completely.
    const QRegularExpression script_or_style_regex(
        QStringLiteral("<(script|style)\\b[^>]*>.*?</\\1\\s*>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    text.replace(script_or_style_regex, QStringLiteral("\n"));

    // Preserve line breaks for HTML break and block-closing tags.
    const QRegularExpression break_tag_regex(
        QStringLiteral("<br\\s*/?>"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(break_tag_regex, QStringLiteral("\n"));

    const QRegularExpression block_close_tag_regex(
        QStringLiteral("</(p|li|div|tr|h[1-6])\\s*>[ \\t]*\\n?"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(block_close_tag_regex, QStringLiteral("\n"));

    // Strip list container tags before converting <li> so <ul><li> does not leave a blank line.
    const QRegularExpression list_container_tag_regex(
        QStringLiteral("</?(?:ul|ol)(?:\\s[^>]*)?>"),
        QRegularExpression::CaseInsensitiveOption);
    text.remove(list_container_tag_regex);

    // Convert <li> list items into plain-text "- " bullets without doubling a preceding newline.
    const QRegularExpression list_item_open_tag_regex(
        QStringLiteral("(?:\\n[ \\t]*)?<li(?:\\s[^>]*)?>"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(list_item_open_tag_regex, QStringLiteral("\n- "));

    // Strip all remaining HTML/XML tags and comments.
    const QRegularExpression any_html_tag_regex(
        QStringLiteral("<[A-Za-z!/?][^>]*>"));
    text.remove(any_html_tag_regex);

    // Strip Markdown images (`![alt](url)` -> `alt`) and links (`[label](url)` -> `label`).
    const QRegularExpression markdown_image_regex(QStringLiteral("!\\[([^\\]]*)\\]\\([^)]*\\)"));
    text.replace(markdown_image_regex, QStringLiteral("\\1"));
    const QRegularExpression markdown_link_regex(QStringLiteral("\\[([^\\]]+)\\]\\([^)]*\\)"));
    text.replace(markdown_link_regex, QStringLiteral("\\1"));

    // Strip common inline Markdown emphasis and code backticks.
    const QRegularExpression markdown_bold_regex(QStringLiteral("\\*\\*([^*]+)\\*\\*|__([^_]+)__"));
    text.replace(markdown_bold_regex, QStringLiteral("\\1\\2"));
    const QRegularExpression markdown_code_regex(QStringLiteral("`([^`]+)`"));
    text.replace(markdown_code_regex, QStringLiteral("\\1"));

    // Decode common safe non-markup entities in plain text.
    text.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&#39;"), QStringLiteral("'"), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&apos;"), QStringLiteral("'"), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&"), Qt::CaseInsensitive);

    const QRegularExpression heading_prefix_regex(QStringLiteral("^#{1,6}\\s+"));
    const QRegularExpression bullet_prefix_regex(QStringLiteral("^[-*+]\\s+"));
    QStringList cleaned_lines;
    const QStringList raw_lines = text.split(QLatin1Char('\n'));
    cleaned_lines.reserve(raw_lines.size());

    bool previous_was_blank = true;
    for (const QString& raw_line : raw_lines) {
        QString line = raw_line.trimmed();
        if (line.isEmpty()) {
            if (!previous_was_blank) {
                cleaned_lines.append(QString());
                previous_was_blank = true;
            }
            continue;
        }
        line.replace(heading_prefix_regex, QString());
        line.replace(bullet_prefix_regex, QStringLiteral("- "));
        if (line == QStringLiteral("-")) {
            continue;
        }
        cleaned_lines.append(line);
        previous_was_blank = false;
    }

    while (!cleaned_lines.isEmpty() && cleaned_lines.last().isEmpty()) {
        cleaned_lines.removeLast();
    }

    return cleaned_lines.join(QLatin1Char('\n'));
}

void AutoUpdater::ensureWorkerStarted()
{
    if (_workerThread != nullptr) {
        return;
    }

    _workerThread = new QThread();
    _workerThread->setObjectName(QStringLiteral("VChar64AutoUpdaterWorker"));
    _worker = new NetworkWorker(this);
    _worker->moveToThread(_workerThread);

    NetworkWorker* const worker = _worker;
    connect(
        _workerThread,
        &QThread::finished,
        _workerThread,
        [worker]() {
            worker->shutdown();
            delete worker;
        },
        Qt::DirectConnection);

    _workerThread->start();
}

void AutoUpdater::handleWorkerResult(const WorkerResult& result)
{
    switch (result.status) {
    case WorkerResult::Status::kPayload:
        processReleasePayload(result.payload);
        return;
    case WorkerResult::Status::kUpToDate:
        _inProgress = false;
        _rawResponse.clear();
        emit upToDate();
        emit updateCheckFinished();
        return;
    case WorkerResult::Status::kTimedOut:
        failCheck(tr("Update check timed out after %1 ms.").arg(_transferTimeoutMs));
        return;
    case WorkerResult::Status::kOversize:
        failCheck(tr("Release response exceeded maximum allowed size of 256 KiB."));
        return;
    case WorkerResult::Status::kRateLimited:
        failCheck(tr("GitHub API rate limit exceeded. Please try again later."));
        return;
    case WorkerResult::Status::kNonHttpsRedirect:
        failCheck(tr("Update check redirected to non-HTTPS endpoint."));
        return;
    case WorkerResult::Status::kNetworkError:
        failCheck(result.error_string);
        return;
    }
}

void AutoUpdater::failCheck(const QString& reason)
{
    _inProgress = false;
    _rawResponse.clear();
    emit checkFailed(reason);
    emit updateCheckFinished();
}
