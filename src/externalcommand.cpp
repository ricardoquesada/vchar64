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

#include "externalcommand.h"

#include <array>
#include <cstddef>
#include <vector>

#include <QChar>
#include <QFileInfo>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QString>
#include <QStringView>

namespace {

constexpr std::array<QLatin1StringView, 6> kMacroTokens = {
    QLatin1StringView("%projectfile"),
    QLatin1StringView("%projectdir"),
    QLatin1StringView("%projectname"),
    QLatin1StringView("%exportfile"),
    QLatin1StringView("%exportdir"),
    QLatin1StringView("%clibin"),
};

#ifdef Q_OS_WIN
// Appends `raw_value` inside an already-open `cmd.exe` double-quoted literal,
// neutralizing `%VAR%`, embedded `"`, line breaks, and (when
// `followed_by_closing_quote` is true) trailing backslashes without introducing
// empty `""` pairs that `CommandLineToArgvW` would decode as literal quotes.
void AppendWindowsInsideDoubleQuotes(
    QString& output,
    const QString& raw_value,
    bool followed_by_closing_quote)
{
    qsizetype pending_backslashes = 0;
    for (const QChar ch : raw_value) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            pending_backslashes = 0;
            continue;
        }
        if (ch == QLatin1Char('\\')) {
            ++pending_backslashes;
            output.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"')) {
            for (qsizetype i = 0; i < pending_backslashes; ++i) {
                output.append(QLatin1Char('\\'));
            }
            pending_backslashes = 0;
            output.append(QStringLiteral("\"\""));
            continue;
        }
        if (ch == QLatin1Char('%')) {
            for (qsizetype i = 0; i < pending_backslashes; ++i) {
                output.append(QLatin1Char('\\'));
            }
            pending_backslashes = 0;
            output.append(QStringLiteral("\"^%\""));
            continue;
        }
        pending_backslashes = 0;
        output.append(ch);
    }
    if (followed_by_closing_quote) {
        for (qsizetype i = 0; i < pending_backslashes; ++i) {
            output.append(QLatin1Char('\\'));
        }
    }
}

// Escapes `raw_value` for safe inclusion as a double-quoted argument in
// `cmd.exe /C`, neutralizing `%VAR%`, embedded `"`, trailing `\`, and line
// breaks so untrusted paths cannot inject shell commands.
[[nodiscard]] QString QuoteShellArgument(const QString& raw_value)
{
    if (raw_value.isEmpty()) {
        return QStringLiteral("\"\"");
    }

    QString quoted;
    quoted.reserve(raw_value.size() + 4);
    bool in_quotes = false;
    qsizetype pending_backslashes = 0;

    const auto close_quotes = [&]() {
        if (!in_quotes) {
            return;
        }
        for (qsizetype i = 0; i < pending_backslashes; ++i) {
            quoted.append(QLatin1Char('\\'));
        }
        pending_backslashes = 0;
        quoted.append(QLatin1Char('"'));
        in_quotes = false;
    };

    for (const QChar ch : raw_value) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            continue;
        }
        if (ch == QLatin1Char('%')) {
            close_quotes();
            quoted.append(QStringLiteral("^%"));
            continue;
        }
        if (!in_quotes) {
            quoted.append(QLatin1Char('"'));
            in_quotes = true;
        }
        if (ch == QLatin1Char('\\')) {
            ++pending_backslashes;
            quoted.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"')) {
            for (qsizetype i = 0; i < pending_backslashes; ++i) {
                quoted.append(QLatin1Char('\\'));
            }
            pending_backslashes = 0;
            quoted.append(QStringLiteral("\"\""));
            continue;
        }
        pending_backslashes = 0;
        quoted.append(ch);
    }

    close_quotes();
    return quoted.isEmpty() ? QStringLiteral("\"\"") : quoted;
}
#else
// Wraps `raw_value` in POSIX single quotes (`'...'`), replacing internal `'`
// with `'\''` so `$()`, backticks, spaces, globs, and shell operators are
// always treated literally.
[[nodiscard]] QString QuoteShellArgument(const QString& raw_value)
{
    QString quoted;
    quoted.reserve(raw_value.size() + 2);
    quoted.append(QLatin1Char('\''));
    for (const QChar ch : raw_value) {
        if (ch == QLatin1Char('\'')) {
            quoted.append(QStringLiteral("'\\''"));
        } else {
            quoted.append(ch);
        }
    }
    quoted.append(QLatin1Char('\''));
    return quoted;
}

// Escapes internal `'` characters for insertion inside an already-open POSIX
// single-quoted string.
[[nodiscard]] QString EscapeInsideSingleQuotes(const QString& raw_value)
{
    QString escaped;
    escaped.reserve(raw_value.size());
    for (const QChar ch : raw_value) {
        if (ch == QLatin1Char('\'')) {
            escaped.append(QStringLiteral("'\\''"));
        } else {
            escaped.append(ch);
        }
    }
    return escaped;
}

// Tracks nested POSIX quoting and command-substitution (`$(...)` and `` `...` ``)
// scopes so macro expansion inside `"$(basename %projectfile)"` or
// `` "`basename %projectfile`" `` uses the inner subshell's quote context
// instead of breaking out of the outer double quotes.
struct PosixQuoteFrame {
    enum class Kind {
        kRoot,
        kDollarParen,
        kBacktick,
    };

    Kind kind = Kind::kRoot;
    bool in_double_quote = false;
    bool in_single_quote = false;
    bool just_opened_quote = false;
    int paren_depth = 0;
};

// Escapes characters (`\`, `` ` ``, `$`, and `"` when inside an enclosing
// double-quoted backtick) that POSIX `/bin/sh` strips or interprets during
// outer backtick command-substitution scanning before executing the inner
// command.
[[nodiscard]] QString EscapeForEnclosingBackticks(
    const QString& inner_snippet,
    const std::vector<PosixQuoteFrame>& frames)
{
    QString result = inner_snippet;
    // Apply escaping from innermost backtick frame outward so each enclosing
    // backtick layer strips one backslash level and delivers the exact inner
    // command to the subshell.
    for (size_t i = frames.size(); i > 0U; --i) {
        const size_t idx = i - 1U;
        if (frames[idx].kind != PosixQuoteFrame::Kind::kBacktick) {
            continue;
        }
        const bool parent_in_double_quote = (idx > 0U) && frames[idx - 1U].in_double_quote;
        QString wrapped;
        wrapped.reserve(result.size() + 8);
        for (const QChar ch : result) {
            if (ch == QLatin1Char('\\')
                || ch == QLatin1Char('`')
                || ch == QLatin1Char('$')
                || (parent_in_double_quote && ch == QLatin1Char('"'))) {
                wrapped.append(QLatin1Char('\\'));
            }
            wrapped.append(ch);
        }
        result = std::move(wrapped);
    }
    return result;
}
#endif

} // namespace

namespace ExternalCommand {

QString expandMacros(
    const QString& command_template,
    const QString& project_file,
    const QString& export_file,
    const QString& cli_binary,
    bool shell_quote)
{
    const QString project_dir = project_file.isEmpty()
        ? QString()
        : QFileInfo(project_file).absolutePath();
    const QString project_name = project_file.isEmpty()
        ? QString()
        : QFileInfo(project_file).completeBaseName();
    const QString export_dir = export_file.isEmpty()
        ? QString()
        : QFileInfo(export_file).absolutePath();

    const std::array<QString, 6> macro_values = {
        project_file,
        project_dir,
        project_name,
        export_file,
        export_dir,
        cli_binary,
    };

    const QStringView template_view(command_template);
    const qsizetype length = template_view.size();

    QString expanded;
    expanded.reserve(length + 32);

#ifdef Q_OS_WIN
    bool in_double_quote = false;
    bool just_opened_quote = false;
#else
    std::vector<PosixQuoteFrame> quote_stack;
    quote_stack.push_back(PosixQuoteFrame { });
#endif

    qsizetype cursor = 0;
    while (cursor < length) {
        const QChar current = template_view.at(cursor);

        if (current == QLatin1Char('%')) {
            qsizetype matched_length = 0;
            size_t matched_index = 0U;
            const QStringView remaining = template_view.mid(cursor);
            for (size_t i = 0U; i < kMacroTokens.size(); ++i) {
                if (remaining.startsWith(kMacroTokens[i])) {
                    matched_length = kMacroTokens[i].size();
                    matched_index = i;
                    break;
                }
            }

            if (matched_length > 0) {
                const QString& raw_value = macro_values[matched_index];
                const qsizetype next_cursor = cursor + matched_length;
                const bool has_next = (next_cursor < length);

                if (!shell_quote) {
                    expanded.append(raw_value);
                    cursor = next_cursor;
#ifdef Q_OS_WIN
                    just_opened_quote = false;
#else
                    quote_stack.back().just_opened_quote = false;
#endif
                    continue;
                }

#ifdef Q_OS_WIN
                if (in_double_quote && just_opened_quote && has_next
                    && template_view.at(next_cursor) == QLatin1Char('"')) {
                    expanded.chop(1);
                    expanded.append(QuoteShellArgument(raw_value));
                    cursor = next_cursor + 1;
                    in_double_quote = false;
                    just_opened_quote = false;
                    continue;
                }
                if (in_double_quote) {
                    const bool followed_by_closing_quote = has_next
                        && template_view.at(next_cursor) == QLatin1Char('"');
                    AppendWindowsInsideDoubleQuotes(expanded, raw_value, followed_by_closing_quote);
                    cursor = next_cursor;
                    just_opened_quote = false;
                    continue;
                }
                expanded.append(QuoteShellArgument(raw_value));
                cursor = next_cursor;
                just_opened_quote = false;
                continue;
#else
                PosixQuoteFrame& frame = quote_stack.back();
                const auto append_posix_snippet = [&](const QString& snippet) {
                    expanded.append(EscapeForEnclosingBackticks(snippet, quote_stack));
                };

                if (frame.in_single_quote) {
                    if (frame.just_opened_quote && has_next
                        && template_view.at(next_cursor) == QLatin1Char('\'')) {
                        expanded.chop(1);
                        append_posix_snippet(QuoteShellArgument(raw_value));
                        cursor = next_cursor + 1;
                        frame.in_single_quote = false;
                        frame.just_opened_quote = false;
                    } else {
                        append_posix_snippet(EscapeInsideSingleQuotes(raw_value));
                        cursor = next_cursor;
                        frame.just_opened_quote = false;
                    }
                    continue;
                }
                if (frame.in_double_quote) {
                    if (frame.just_opened_quote && has_next
                        && template_view.at(next_cursor) == QLatin1Char('"')) {
                        expanded.chop(1);
                        append_posix_snippet(QuoteShellArgument(raw_value));
                        cursor = next_cursor + 1;
                        frame.in_double_quote = false;
                        frame.just_opened_quote = false;
                        continue;
                    }
                    if (frame.just_opened_quote) {
                        expanded.chop(1);
                    } else {
                        append_posix_snippet(QStringLiteral("\""));
                    }
                    append_posix_snippet(QuoteShellArgument(raw_value));
                    if (has_next && template_view.at(next_cursor) == QLatin1Char('"')) {
                        cursor = next_cursor + 1;
                        frame.in_double_quote = false;
                        frame.just_opened_quote = false;
                    } else {
                        append_posix_snippet(QStringLiteral("\""));
                        cursor = next_cursor;
                        frame.just_opened_quote = true;
                    }
                    continue;
                }
                append_posix_snippet(QuoteShellArgument(raw_value));
                cursor = next_cursor;
                frame.just_opened_quote = false;
                continue;
#endif
            }
        }

        if (shell_quote) {
#ifdef Q_OS_WIN
            if (current == QLatin1Char('"')) {
                in_double_quote = !in_double_quote;
                just_opened_quote = in_double_quote;
                expanded.append(current);
                ++cursor;
                continue;
            }
#else
            PosixQuoteFrame& frame = quote_stack.back();
            if (current == QLatin1Char('\\') && !frame.in_single_quote && cursor + 1 < length) {
                const QChar escaped_next = template_view.at(cursor + 1);
                expanded.append(current);
                expanded.append(escaped_next);
                cursor += 2;
                frame.just_opened_quote = false;
                continue;
            }
            if (current == QLatin1Char('$') && !frame.in_single_quote
                && cursor + 1 < length && template_view.at(cursor + 1) == QLatin1Char('(')) {
                frame.just_opened_quote = false;
                PosixQuoteFrame nested;
                nested.kind = PosixQuoteFrame::Kind::kDollarParen;
                quote_stack.push_back(nested);
                expanded.append(QStringLiteral("$("));
                cursor += 2;
                continue;
            }
            if (current == QLatin1Char('`') && !frame.in_single_quote) {
                if (frame.kind == PosixQuoteFrame::Kind::kBacktick && !frame.in_double_quote) {
                    quote_stack.pop_back();
                    quote_stack.back().just_opened_quote = false;
                } else {
                    frame.just_opened_quote = false;
                    PosixQuoteFrame nested;
                    nested.kind = PosixQuoteFrame::Kind::kBacktick;
                    quote_stack.push_back(nested);
                }
                expanded.append(current);
                ++cursor;
                continue;
            }
            if (!frame.in_single_quote && !frame.in_double_quote
                && frame.kind == PosixQuoteFrame::Kind::kDollarParen) {
                if (current == QLatin1Char('(')) {
                    ++frame.paren_depth;
                    frame.just_opened_quote = false;
                    expanded.append(current);
                    ++cursor;
                    continue;
                }
                if (current == QLatin1Char(')')) {
                    if (frame.paren_depth > 0) {
                        --frame.paren_depth;
                        frame.just_opened_quote = false;
                    } else {
                        quote_stack.pop_back();
                        quote_stack.back().just_opened_quote = false;
                    }
                    expanded.append(current);
                    ++cursor;
                    continue;
                }
            }
            if (current == QLatin1Char('\'') && !frame.in_double_quote) {
                frame.in_single_quote = !frame.in_single_quote;
                frame.just_opened_quote = frame.in_single_quote;
                expanded.append(current);
                ++cursor;
                continue;
            }
            if (current == QLatin1Char('"') && !frame.in_single_quote) {
                frame.in_double_quote = !frame.in_double_quote;
                frame.just_opened_quote = frame.in_double_quote;
                expanded.append(current);
                ++cursor;
                continue;
            }
#endif
        }

        expanded.append(current);
#ifdef Q_OS_WIN
        just_opened_quote = false;
#else
        quote_stack.back().just_opened_quote = false;
#endif
        ++cursor;
    }

    return expanded;
}

QString buildWindowsCmdNativeArguments(const QString& expanded_command)
{
    return QStringLiteral("/S /C \"") + expanded_command + QLatin1Char('"');
}

} // namespace ExternalCommand
