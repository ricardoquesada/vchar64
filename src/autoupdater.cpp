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
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

#include <QByteArray>
#include <QByteArrayView>
#include <QChar>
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
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVersionNumber>
#include <Qt>
#include <QtGlobal>

namespace {

// Multiplier on the per-chunk idle timeout bounding total wall-clock request
// time against slow-drip responses that repeatedly reset the idle timer.
constexpr int64_t kOverallDeadlineMultiplier = 3;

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

[[nodiscard]] bool IsAsciiSpace(QChar character) noexcept
{
    return character == QLatin1Char(' ')
        || character == QLatin1Char('\t')
        || character == QLatin1Char('\n')
        || character == QLatin1Char('\r')
        || character == QLatin1Char('\f')
        || character == QLatin1Char('\v');
}

[[nodiscard]] bool IsHtmlTagStarter(QChar character) noexcept
{
    const ushort code = character.unicode();
    return (code >= 'A' && code <= 'Z')
        || (code >= 'a' && code <= 'z')
        || code == '!'
        || code == '/'
        || code == '?';
}

// Strips all `<tag_name ...>...</tag_name>` blocks in strict O(N) time without
// backtracking regexes. Unclosed opening tags drop to end-of-string.
[[nodiscard]] QString StripHtmlBlockElementLinear(const QString& input, QStringView tag_name)
{
    const qsizetype length = input.size();
    const qsizetype tag_len = tag_name.size();
    QString out;
    out.reserve(length);

    qsizetype pos = 0;
    while (pos < length) {
        const qsizetype open_lt = input.indexOf(QLatin1Char('<'), pos);
        if (open_lt < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        const qsizetype name_start = open_lt + 1;
        const qsizetype name_end = name_start + tag_len;
        const bool matches_open = (name_end <= length)
            && (QStringView(input).mid(name_start, tag_len).compare(tag_name, Qt::CaseInsensitive) == 0)
            && (name_end == length
                || IsAsciiSpace(input[name_end])
                || input[name_end] == QLatin1Char('>')
                || input[name_end] == QLatin1Char('/'));
        if (!matches_open) {
            out.append(QStringView(input).mid(pos, (open_lt + 1) - pos));
            pos = open_lt + 1;
            continue;
        }

        const qsizetype open_gt = input.indexOf(QLatin1Char('>'), name_end);
        if (open_gt < 0) {
            // Unclosed `<script`/`<style` opening tag: fail closed and drop to end-of-string.
            out.append(QStringView(input).mid(pos, open_lt - pos));
            break;
        }

        out.append(QStringView(input).mid(pos, open_lt - pos));
        out.append(QLatin1Char('\n'));

        qsizetype search_pos = open_gt + 1;
        qsizetype close_gt = -1;
        while (search_pos < length) {
            const qsizetype close_lt = input.indexOf(QLatin1String("</"), search_pos);
            if (close_lt < 0) {
                break;
            }
            const qsizetype close_name_start = close_lt + 2;
            const qsizetype close_name_end = close_name_start + tag_len;
            if (close_name_end <= length
                && QStringView(input).mid(close_name_start, tag_len).compare(tag_name, Qt::CaseInsensitive) == 0) {
                qsizetype scan = close_name_end;
                while (scan < length && IsAsciiSpace(input[scan])) {
                    ++scan;
                }
                if (scan < length && input[scan] == QLatin1Char('>')) {
                    close_gt = scan;
                    break;
                }
            }
            search_pos = close_lt + 2;
        }

        if (close_gt < 0) {
            // Unclosed <script>/<style>: fail closed and drop the remainder.
            break;
        }
        pos = close_gt + 1;
    }
    return out;
}

// Returns true when `view` consists solely of ASCII whitespace.
[[nodiscard]] bool IsAllAsciiSpace(QStringView view) noexcept
{
    for (const QChar character : view) {
        if (!IsAsciiSpace(character)) {
            return false;
        }
    }
    return true;
}

// Returns true when `tag` matches one of the block-closing HTML element names.
[[nodiscard]] bool IsBlockClosingTagName(QStringView tag) noexcept
{
    if (tag.compare(QStringView(u"p"), Qt::CaseInsensitive) == 0
        || tag.compare(QStringView(u"li"), Qt::CaseInsensitive) == 0
        || tag.compare(QStringView(u"div"), Qt::CaseInsensitive) == 0
        || tag.compare(QStringView(u"tr"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (tag.size() == 2
        && (tag[0] == QLatin1Char('h') || tag[0] == QLatin1Char('H'))
        && tag[1] >= QLatin1Char('1') && tag[1] <= QLatin1Char('6')) {
        return true;
    }
    return false;
}

// Strips HTML/XML tags in a single O(N) pass while converting `<br>`, block
// closing tags, and `<li>` items into plain-text newlines and bullets.
[[nodiscard]] QString StripHtmlTagsLinear(const QString& input)
{
    const qsizetype length = input.size();
    QString out;
    out.reserve(length);

    qsizetype pos = 0;
    while (pos < length) {
        const qsizetype tag_open = input.indexOf(QLatin1Char('<'), pos);
        if (tag_open < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        if (tag_open + 1 >= length || !IsHtmlTagStarter(input[tag_open + 1])) {
            out.append(QStringView(input).mid(pos, (tag_open + 1) - pos));
            pos = tag_open + 1;
            continue;
        }
        const qsizetype tag_close = input.indexOf(QLatin1Char('>'), tag_open + 1);
        if (tag_close < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }

        out.append(QStringView(input).mid(pos, tag_open - pos));
        const QStringView inner = QStringView(input).mid(tag_open + 1, tag_close - tag_open - 1);
        pos = tag_close + 1;

        const bool is_closing = !inner.isEmpty() && inner[0] == QLatin1Char('/');
        const QStringView body = is_closing ? inner.mid(1) : inner;
        qsizetype name_len = 0;
        while (name_len < body.size()) {
            const QChar character = body[name_len];
            if (IsAsciiSpace(character) || character == QLatin1Char('/')) {
                break;
            }
            ++name_len;
        }
        const QStringView tag_name = body.left(name_len);
        const QStringView tail = body.mid(name_len);

        if (!is_closing && tag_name.compare(QStringView(u"br"), Qt::CaseInsensitive) == 0) {
            qsizetype tail_pos = 0;
            while (tail_pos < tail.size() && IsAsciiSpace(tail[tail_pos])) {
                ++tail_pos;
            }
            if (tail_pos < tail.size() && tail[tail_pos] == QLatin1Char('/')) {
                ++tail_pos;
            }
            if (tail_pos == tail.size()) {
                out.append(QLatin1Char('\n'));
            }
            continue;
        }

        if (is_closing && IsBlockClosingTagName(tag_name) && IsAllAsciiSpace(tail)) {
            out.append(QLatin1Char('\n'));
            while (pos < length && (input[pos] == QLatin1Char(' ') || input[pos] == QLatin1Char('\t'))) {
                ++pos;
            }
            if (pos < length && input[pos] == QLatin1Char('\n')) {
                ++pos;
            }
            continue;
        }

        if (!is_closing
            && tag_name.compare(QStringView(u"li"), Qt::CaseInsensitive) == 0
            && (tail.isEmpty() || IsAsciiSpace(tail[0]))) {
            // Mirror `(?:\n[ \t]*)?<li(?:\s[^>]*)?>` so a preceding newline +
            // indentation does not double up before "\n- ".
            qsizetype trim_pos = out.size();
            while (trim_pos > 0
                && (out[trim_pos - 1] == QLatin1Char(' ') || out[trim_pos - 1] == QLatin1Char('\t'))) {
                --trim_pos;
            }
            if (trim_pos > 0 && out[trim_pos - 1] == QLatin1Char('\n')) {
                out.truncate(trim_pos - 1);
            }
            out.append(QStringLiteral("\n- "));
            continue;
        }
        // All other tags (including <ul>, </ul>, <ol>, </ol>, <b>, comments) are stripped.
    }
    return out;
}

// Strips Markdown images (`![alt](url)` -> `alt`) and links
// (`[label](url)` -> `label`) in strict O(N) time.
[[nodiscard]] QString StripMarkdownLinksLinear(const QString& input)
{
    const qsizetype length = input.size();
    QString out;
    out.reserve(length);

    qsizetype pos = 0;
    while (pos < length) {
        const qsizetype open_bracket = input.indexOf(QLatin1Char('['), pos);
        if (open_bracket < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        const qsizetype close_bracket = input.indexOf(QLatin1Char(']'), open_bracket + 1);
        if (close_bracket < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        if (close_bracket + 1 >= length || input[close_bracket + 1] != QLatin1Char('(')) {
            out.append(QStringView(input).mid(pos, (close_bracket + 1) - pos));
            pos = close_bracket + 1;
            continue;
        }
        const qsizetype close_paren = input.indexOf(QLatin1Char(')'), close_bracket + 2);
        if (close_paren < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }

        const bool is_image = (open_bracket > pos) && (input[open_bracket - 1] == QLatin1Char('!'));
        const qsizetype label_len = close_bracket - (open_bracket + 1);
        if (is_image || label_len > 0) {
            const qsizetype prefix_end = is_image ? (open_bracket - 1) : open_bracket;
            out.append(QStringView(input).mid(pos, prefix_end - pos));
            out.append(QStringView(input).mid(open_bracket + 1, label_len));
            pos = close_paren + 1;
        } else {
            out.append(QStringView(input).mid(pos, (close_bracket + 1) - pos));
            pos = close_bracket + 1;
        }
    }
    return out;
}

// Strips paired `**...**` / `***...***` or `__...__` / `___...___` inline
// spans (preserving internal single delimiters and never pairing across
// newlines) in strict O(N) time.
[[nodiscard]] QString StripMarkdownDoubleDelimiterLinear(const QString& input, QChar delimiter)
{
    const qsizetype length = input.size();
    const std::array<QChar, 2> pair { delimiter, delimiter };
    const QStringView pair_view(pair.data(), static_cast<qsizetype>(pair.size()));
    QString out;
    out.reserve(length);

    qsizetype pos = 0;
    while (pos < length) {
        const qsizetype open = input.indexOf(delimiter, pos);
        if (open < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        if (open + 1 >= length || input[open + 1] != delimiter) {
            out.append(QStringView(input).mid(pos, (open + 1) - pos));
            pos = open + 1;
            continue;
        }
        const qsizetype close = input.indexOf(pair_view, open + 2);
        if (close < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        if (close > open + 2) {
            const QStringView inner = QStringView(input).mid(open + 2, close - (open + 2));
            const qsizetype newline_offset = inner.indexOf(QLatin1Char('\n'));
            if (newline_offset >= 0) {
                const qsizetype resume_pos = open + 2 + newline_offset + 1;
                out.append(QStringView(input).mid(pos, resume_pos - pos));
                pos = resume_pos;
                continue;
            }

            const bool is_triple = (input[open + 2] == delimiter)
                && (close > open + 3)
                && (close + 2 < length)
                && (input[close + 2] == delimiter);
            const qsizetype content_start = is_triple ? (open + 3) : (open + 2);
            const qsizetype next_pos = is_triple ? (close + 3) : (close + 2);
            out.append(QStringView(input).mid(pos, open - pos));
            out.append(QStringView(input).mid(content_start, close - content_start));
            pos = next_pos;
        } else {
            out.append(QStringView(input).mid(pos, (close + 1) - pos));
            pos = close + 1;
        }
    }
    return out;
}

// Strips inline Markdown `` `code` `` spans in strict O(N) time.
[[nodiscard]] QString StripMarkdownInlineCodeLinear(const QString& input)
{
    const qsizetype length = input.size();
    QString out;
    out.reserve(length);

    qsizetype pos = 0;
    while (pos < length) {
        const qsizetype open = input.indexOf(QLatin1Char('`'), pos);
        if (open < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        const qsizetype close = input.indexOf(QLatin1Char('`'), open + 1);
        if (close < 0) {
            out.append(QStringView(input).mid(pos));
            break;
        }
        if (close > open + 1) {
            out.append(QStringView(input).mid(pos, open - pos));
            out.append(QStringView(input).mid(open + 1, close - (open + 1)));
            pos = close + 1;
        } else {
            out.append(QStringView(input).mid(pos, (open + 1) - pos));
            pos = open + 1;
        }
    }
    return out;
}

// Removes a leading Markdown heading (`#{1,6}\s+`) and normalizes leading
// bullets (`[-*+]\s+` -> `"- "`) on a trimmed line in O(line_len) time.
void NormalizeMarkdownLinePrefix(QString& line)
{
    qsizetype hash_count = 0;
    while (hash_count < 6 && hash_count < line.size() && line[hash_count] == QLatin1Char('#')) {
        ++hash_count;
    }
    if (hash_count > 0 && hash_count < line.size() && line[hash_count].isSpace()) {
        qsizetype content_start = hash_count;
        while (content_start < line.size() && line[content_start].isSpace()) {
            ++content_start;
        }
        line.remove(0, content_start);
    }

    if (line.size() >= 2
        && (line[0] == QLatin1Char('-') || line[0] == QLatin1Char('*') || line[0] == QLatin1Char('+'))
        && line[1].isSpace()) {
        qsizetype content_start = 1;
        while (content_start < line.size() && line[content_start].isSpace()) {
            ++content_start;
        }
        line.replace(0, content_start, QStringLiteral("- "));
    }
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

    NetworkWorker(const NetworkWorker&) = delete;
    NetworkWorker& operator=(const NetworkWorker&) = delete;

    ~NetworkWorker() override
    {
        shutdown();
    }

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

        abortActiveReply();
        if (qnam_factory) {
            _qnam = qnam_factory(this);
            _usingCustomQnam = (_qnam != nullptr);
            if (!_qnam) {
                _qnam = std::make_unique<QNetworkAccessManager>(this);
            }
        } else if (!_qnam || _usingCustomQnam) {
            _qnam = std::make_unique<QNetworkAccessManager>(this);
            _usingCustomQnam = false;
        }
        if (!_timeoutTimer) {
            _timeoutTimer = std::make_unique<QTimer>(this);
            _timeoutTimer->setSingleShot(true);
            connect(_timeoutTimer.get(), &QTimer::timeout, this, [this]() {
                onTransferTimeout();
            });
        }
        if (!_overallDeadlineTimer) {
            _overallDeadlineTimer = std::make_unique<QTimer>(this);
            _overallDeadlineTimer->setSingleShot(true);
            connect(_overallDeadlineTimer.get(), &QTimer::timeout, this, [this]() {
                onTransferTimeout();
            });
        }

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
        // Give QNetworkRequest's built-in transfer timeout a small margin above
        // `_timeoutTimer` so `_timeoutTimer` wins cleanly while still keeping
        // Qt's fallback active if the timer is delayed.
        const int qt_transfer_timeout_ms = (_transferTimeoutMs <= (std::numeric_limits<int>::max() - 1000))
            ? (_transferTimeoutMs + 1000)
            : std::numeric_limits<int>::max();
        request.setTransferTimeout(qt_transfer_timeout_ms);

        _reply = _qnam->get(request);
        _reply->setReadBufferSize(static_cast<qint64>(AutoUpdater::kMaxResponseBytes) + 1);
        connect(_reply, &QIODevice::readyRead, this, [this]() {
            onReadyRead();
        });
        connect(_reply, &QNetworkReply::finished, this, [this]() {
            onFinished();
        });

        _timeoutTimer->start(_transferTimeoutMs);
        const int64_t overall_deadline_ms = std::min<int64_t>(
            static_cast<int64_t>(_transferTimeoutMs) * kOverallDeadlineMultiplier,
            static_cast<int64_t>(std::numeric_limits<int>::max()));
        _overallDeadlineTimer->start(static_cast<int>(overall_deadline_ms));
    }

    // Tears down all network objects on the worker thread before thread exit.
    void shutdown()
    {
        _shuttingDown.store(true, std::memory_order_release);
        if (_timeoutTimer) {
            _timeoutTimer->stop();
        }
        if (_overallDeadlineTimer) {
            _overallDeadlineTimer->stop();
        }
        abortActiveReply();
        _rawResponse.clear();
        _overallDeadlineTimer.reset();
        _timeoutTimer.reset();
        _qnam.reset();
        _usingCustomQnam = false;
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
            if (_overallDeadlineTimer) {
                _overallDeadlineTimer->stop();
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
        if (_timeoutTimer) {
            _timeoutTimer->stop();
        }
        if (_overallDeadlineTimer) {
            _overallDeadlineTimer->stop();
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
        if (_overallDeadlineTimer) {
            _overallDeadlineTimer->stop();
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

        const QNetworkReply::NetworkError reply_error = finished_reply->error();
        const bool was_timed_out = _timedOut
            || (reply_error == QNetworkReply::TimeoutError)
            || (reply_error == QNetworkReply::OperationCanceledError);
        const int http_status = finished_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

        if (!was_timed_out && http_status == 404) {
            _rawResponse.clear();
            finished_reply->deleteLater();
            deliverResult(WorkerResult { WorkerResult::Status::kUpToDate, { }, { } });
            return;
        }

        if (was_timed_out || reply_error != QNetworkReply::NoError) {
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
    std::unique_ptr<QTimer> _overallDeadlineTimer;
    QNetworkReply* _reply = nullptr;
    QByteArray _rawResponse;
    bool _oversizeAborted = false;
    bool _usingCustomQnam = false;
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

    _inProgress = true;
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
    bool current_is_prerelease = false;
    const QVersionNumber current_version = ParseSemanticVersion(
        _currentVersion,
        &normalized_current_version,
        &current_is_prerelease);

    if (raw_tag.isEmpty() || new_version.isNull() || current_version.isNull()) {
        failCheck(tr("Invalid or missing version tag in GitHub release response."));
        return;
    }

    const int version_comparison = QVersionNumber::compare(
        new_version.normalized(),
        current_version.normalized());
    const bool is_newer_release = (version_comparison > 0)
        || (version_comparison == 0 && current_is_prerelease && !is_prerelease_tag);
    if (is_prerelease_tag || !is_newer_release) {
        emit upToDate();
        emit updateCheckFinished();
        return;
    }

    const QString raw_url = release.value(QStringLiteral("html_url")).toString().trimmed();
    const QUrl parsed_download_url(raw_url, QUrl::StrictMode);
    const bool is_expected_github_release = isStrictHttpsUrl(parsed_download_url)
        && parsed_download_url.host().toLower() == QLatin1String("github.com")
        && parsed_download_url.path().startsWith(QLatin1String("/ricardoquesada/vchar64/"))
        && !parsed_download_url.path().contains(QLatin1String(".."));
    if (raw_url.isEmpty() || !is_expected_github_release) {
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
        && !url.host().isEmpty()
        && url.userInfo().isEmpty();
}

QString AutoUpdater::sanitizeReleaseNotesToPlainText(const QString& raw_notes)
{
    if (raw_notes.isEmpty()) {
        return { };
    }

    QString text = raw_notes;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Strip embedded <script>...</script> and <style>...</style> blocks, HTML
    // tags, and Markdown formatting in guaranteed linear O(N) passes.
    text = StripHtmlBlockElementLinear(text, QStringView(u"script"));
    text = StripHtmlBlockElementLinear(text, QStringView(u"style"));
    text = StripHtmlTagsLinear(text);
    text = StripMarkdownLinksLinear(text);
    text = StripMarkdownDoubleDelimiterLinear(text, QLatin1Char('*'));
    text = StripMarkdownDoubleDelimiterLinear(text, QLatin1Char('_'));
    text = StripMarkdownInlineCodeLinear(text);

    // Decode common safe non-markup entities in plain text.
    text.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&#39;"), QStringLiteral("'"), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&apos;"), QStringLiteral("'"), Qt::CaseInsensitive);
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&"), Qt::CaseInsensitive);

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
        NormalizeMarkdownLinePrefix(line);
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
    emit checkFailed(reason);
    emit updateCheckFinished();
}
