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
#include <QtGlobal>

namespace {

constexpr std::array<QLatin1StringView, 6> kMacroTokens = {
    QLatin1StringView("%projectfile"),
    QLatin1StringView("%projectdir"),
    QLatin1StringView("%projectname"),
    QLatin1StringView("%exportfile"),
    QLatin1StringView("%exportdir"),
    QLatin1StringView("%clibin"),
};

// Appends `raw_value` inside an already-open `cmd.exe` double-quoted literal,
// neutralizing `%VAR%`, embedded `"`, line breaks, and (when
// `followed_by_closing_quote` is true) trailing backslashes — including any
// literal backslashes already at the end of `output` — without introducing
// empty `""` pairs that `CommandLineToArgvW` would decode as literal quotes.
void AppendWindowsInsideDoubleQuotes(
    QString& output,
    const QString& raw_value,
    bool followed_by_closing_quote)
{
    qsizetype pending_backslashes = 0;
    for (qsizetype index = output.size() - 1; index >= 0 && output.at(index) == QLatin1Char('\\'); --index) {
        ++pending_backslashes;
    }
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
[[nodiscard]] QString QuoteWindowsShellArgument(const QString& raw_value)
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

#ifndef Q_OS_WIN
// Wraps `raw_value` in POSIX single quotes (`'...'`), replacing internal `'`
// with `'\''` so `$()`, backticks, spaces, globs, and shell operators are
// always treated literally.
[[nodiscard]] QString QuotePosixShellArgument(const QString& raw_value)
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

// Escapes `\`, `"`, `$`, and `` ` `` with backslashes for safe literal
// inclusion inside a POSIX double-quoted string (including nested `"..."`
// inside `"${...}"` parameter expansions).
[[nodiscard]] QString EscapeInsideDoubleQuotes(const QString& raw_value)
{
    QString escaped;
    escaped.reserve(raw_value.size() + 8);
    for (const QChar ch : raw_value) {
        if (ch == QLatin1Char('\\')
            || ch == QLatin1Char('"')
            || ch == QLatin1Char('$')
            || ch == QLatin1Char('`')) {
            escaped.append(QLatin1Char('\\'));
        }
        escaped.append(ch);
    }
    return escaped;
}

// Tracks nested POSIX quoting, `$(...)` command-substitution, and `${...}`
// parameter-expansion scopes. Backtick substitutions are unescaped and
// expanded recursively via `ExpandPosixSegment()` per POSIX 2.6.3 so
// double-quoted backticks (e.g. `` "`echo \"%projectfile\"`" ``) and nested
// backticks apply exact per-layer backslash rules.
struct PosixQuoteFrame {
    enum class Kind {
        kRoot,
        kDollarParen,
        kDollarBrace,
    };

    Kind kind = Kind::kRoot;
    bool parent_in_double_quote = false;
    bool in_double_quote = false;
    bool in_single_quote = false;
    bool just_opened_quote = false;
    bool at_command_position = true;
    bool at_word_start = true;
    int paren_depth = 0;
    int case_depth = 0;
};

constexpr int kMaxBacktickRecursionDepth = 32;

// Returns true when `ch` delimits POSIX shell words at command boundaries.
[[nodiscard]] bool IsPosixWordBoundary(QChar ch) noexcept
{
    return ch.isSpace()
        || ch == QLatin1Char(';')
        || ch == QLatin1Char('&')
        || ch == QLatin1Char('|')
        || ch == QLatin1Char('(')
        || ch == QLatin1Char(')');
}

// Returns true when `segment` starting at `pos` matches `keyword` delimited on
// both sides by POSIX word boundaries (or segment ends).
[[nodiscard]] bool MatchesPosixKeywordAt(
    QStringView segment,
    qsizetype pos,
    QLatin1StringView keyword) noexcept
{
    if (pos > 0 && !IsPosixWordBoundary(segment.at(pos - 1))) {
        return false;
    }
    if (!segment.mid(pos).startsWith(keyword)) {
        return false;
    }
    const qsizetype end_pos = pos + keyword.size();
    return (end_pos >= segment.size()) || IsPosixWordBoundary(segment.at(end_pos));
}

// Scans from `open_pos + 1` (just after an opening `` ` ``) to find the index
// of the matching unescaped closing `` ` ``, skipping `\` + next-char pairs.
// Returns -1 if no closing backtick is found.
[[nodiscard]] qsizetype FindClosingBacktick(QStringView segment, qsizetype open_pos) noexcept
{
    qsizetype i = open_pos + 1;
    while (i < segment.size()) {
        const QChar ch = segment.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < segment.size()) {
            i += 2;
            continue;
        }
        if (ch == QLatin1Char('`')) {
            return i;
        }
        ++i;
    }
    return -1;
}

// Removes one POSIX 2.6.3 backtick quoting layer (`\\`, `` \` ``, `\$`, and
// `\"` when the backtick is enclosed in double quotes).
[[nodiscard]] QString UnescapeBacktickBody(QStringView raw_body, bool parent_in_double_quote)
{
    QString out;
    out.reserve(raw_body.size());
    qsizetype i = 0;
    while (i < raw_body.size()) {
        const QChar ch = raw_body.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < raw_body.size()) {
            const QChar next = raw_body.at(i + 1);
            if (next == QLatin1Char('\\')
                || next == QLatin1Char('`')
                || next == QLatin1Char('$')
                || (parent_in_double_quote && next == QLatin1Char('"'))) {
                out.append(next);
                i += 2;
                continue;
            }
        }
        out.append(ch);
        ++i;
    }
    return out;
}

// Adds one POSIX 2.6.3 backtick quoting layer so the outer shell delivers
// `inner_command` verbatim to the backtick subshell.
[[nodiscard]] QString EscapeForBacktick(const QString& inner_command, bool parent_in_double_quote)
{
    QString wrapped;
    wrapped.reserve(inner_command.size() + 8);
    for (const QChar ch : inner_command) {
        if (ch == QLatin1Char('\\')
            || ch == QLatin1Char('`')
            || ch == QLatin1Char('$')
            || (parent_in_double_quote && ch == QLatin1Char('"'))) {
            wrapped.append(QLatin1Char('\\'));
        }
        wrapped.append(ch);
    }
    return wrapped;
}

// Expands macros inside a POSIX shell command segment with full quote,
// `${...}`, `$(...)`, `case...esac`, and recursive backtick-layer tracking.
[[nodiscard]] QString ExpandPosixSegment(
    QStringView segment,
    const std::array<QString, 6>& macro_values,
    int backtick_depth)
{
    const qsizetype length = segment.size();
    QString expanded;
    expanded.reserve(length + 32);

    std::vector<PosixQuoteFrame> quote_stack;
    quote_stack.push_back(PosixQuoteFrame { });

    qsizetype cursor = 0;
    while (cursor < length) {
        const QChar current = segment.at(cursor);

        // Per POSIX 2.3 rule 10, an unquoted `#` at word start begins a comment
        // running to the next newline (not including the newline); copy it
        // verbatim without altering quote state or expanding macros inside.
        {
            PosixQuoteFrame& comment_frame = quote_stack.back();
            if (!comment_frame.in_single_quote && !comment_frame.in_double_quote
                && comment_frame.at_word_start && current == QLatin1Char('#')) {
                while (cursor < length && segment.at(cursor) != QLatin1Char('\n')) {
                    expanded.append(segment.at(cursor));
                    ++cursor;
                }
                comment_frame.just_opened_quote = false;
                comment_frame.at_word_start = true;
                continue;
            }
        }

        if (current == QLatin1Char('%')) {
            qsizetype matched_length = 0;
            size_t matched_index = 0U;
            const QStringView remaining = segment.mid(cursor);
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
                PosixQuoteFrame& frame = quote_stack.back();
                frame.at_command_position = false;
                frame.at_word_start = false;

                // Per POSIX 2.6.2, inside double-quoted `${...}` parameter
                // expansion, single quotes are literal and nested `"..."`
                // stays double-quoted rather than closing the outer quote.
                if (frame.kind == PosixQuoteFrame::Kind::kDollarBrace && frame.parent_in_double_quote) {
                    if (frame.in_double_quote) {
                        expanded.append(EscapeInsideDoubleQuotes(raw_value));
                    } else {
                        expanded.append(QLatin1Char('"'));
                        expanded.append(EscapeInsideDoubleQuotes(raw_value));
                        expanded.append(QLatin1Char('"'));
                    }
                    cursor = next_cursor;
                    frame.just_opened_quote = false;
                    continue;
                }

                if (frame.in_single_quote) {
                    if (frame.just_opened_quote && has_next
                        && segment.at(next_cursor) == QLatin1Char('\'')) {
                        expanded.chop(1);
                        expanded.append(QuotePosixShellArgument(raw_value));
                        cursor = next_cursor + 1;
                        frame.in_single_quote = false;
                        frame.just_opened_quote = false;
                    } else {
                        expanded.append(EscapeInsideSingleQuotes(raw_value));
                        cursor = next_cursor;
                        frame.just_opened_quote = false;
                    }
                    continue;
                }
                if (frame.in_double_quote) {
                    if (frame.just_opened_quote && has_next
                        && segment.at(next_cursor) == QLatin1Char('"')) {
                        expanded.chop(1);
                        expanded.append(QuotePosixShellArgument(raw_value));
                        cursor = next_cursor + 1;
                        frame.in_double_quote = false;
                        frame.just_opened_quote = false;
                        continue;
                    }
                    if (frame.just_opened_quote) {
                        expanded.chop(1);
                    } else {
                        expanded.append(QLatin1Char('"'));
                    }
                    expanded.append(QuotePosixShellArgument(raw_value));
                    if (has_next && segment.at(next_cursor) == QLatin1Char('"')) {
                        cursor = next_cursor + 1;
                        frame.in_double_quote = false;
                        frame.just_opened_quote = false;
                    } else {
                        expanded.append(QLatin1Char('"'));
                        cursor = next_cursor;
                        frame.just_opened_quote = true;
                    }
                    continue;
                }
                expanded.append(QuotePosixShellArgument(raw_value));
                cursor = next_cursor;
                frame.just_opened_quote = false;
                continue;
            }
        }

        PosixQuoteFrame& frame = quote_stack.back();
        if (current == QLatin1Char('\\') && !frame.in_single_quote && cursor + 1 < length) {
            expanded.append(current);
            expanded.append(segment.at(cursor + 1));
            cursor += 2;
            frame.just_opened_quote = false;
            frame.at_command_position = false;
            frame.at_word_start = false;
            continue;
        }
        if (current == QLatin1Char('$') && !frame.in_single_quote && cursor + 1 < length) {
            const QChar next_char = segment.at(cursor + 1);
            if (next_char == QLatin1Char('(')) {
                frame.just_opened_quote = false;
                frame.at_command_position = false;
                frame.at_word_start = false;
                PosixQuoteFrame nested;
                nested.kind = PosixQuoteFrame::Kind::kDollarParen;
                quote_stack.push_back(nested);
                expanded.append(QStringLiteral("$("));
                cursor += 2;
                continue;
            }
            if (next_char == QLatin1Char('{')) {
                const bool enclosing_double_quote = frame.in_double_quote
                    || (frame.kind == PosixQuoteFrame::Kind::kDollarBrace && frame.parent_in_double_quote);
                frame.just_opened_quote = false;
                frame.at_command_position = false;
                frame.at_word_start = false;
                PosixQuoteFrame nested;
                nested.kind = PosixQuoteFrame::Kind::kDollarBrace;
                nested.parent_in_double_quote = enclosing_double_quote;
                nested.at_command_position = false;
                nested.at_word_start = false;
                quote_stack.push_back(nested);
                expanded.append(QStringLiteral("${"));
                cursor += 2;
                continue;
            }
        }
        if (current == QLatin1Char('}') && frame.kind == PosixQuoteFrame::Kind::kDollarBrace
            && !frame.in_single_quote && !frame.in_double_quote) {
            quote_stack.pop_back();
            quote_stack.back().just_opened_quote = false;
            quote_stack.back().at_command_position = false;
            quote_stack.back().at_word_start = false;
            expanded.append(current);
            ++cursor;
            continue;
        }
        if (current == QLatin1Char('`') && !frame.in_single_quote && backtick_depth < kMaxBacktickRecursionDepth) {
            const bool parent_in_double_quote = frame.in_double_quote
                || (frame.kind == PosixQuoteFrame::Kind::kDollarBrace && frame.parent_in_double_quote);
            frame.just_opened_quote = false;
            frame.at_command_position = false;
            frame.at_word_start = false;
            const qsizetype close_pos = FindClosingBacktick(segment, cursor);
            const QStringView raw_inner = (close_pos >= 0)
                ? segment.mid(cursor + 1, close_pos - cursor - 1)
                : segment.mid(cursor + 1);
            const QString inner_unescaped = UnescapeBacktickBody(raw_inner, parent_in_double_quote);
            const QString inner_expanded = ExpandPosixSegment(inner_unescaped, macro_values, backtick_depth + 1);
            expanded.append(QLatin1Char('`'));
            if (inner_expanded == inner_unescaped) {
                expanded.append(raw_inner);
            } else {
                expanded.append(EscapeForBacktick(inner_expanded, parent_in_double_quote));
            }
            if (close_pos >= 0) {
                expanded.append(QLatin1Char('`'));
                cursor = close_pos + 1;
            } else {
                cursor = length;
            }
            continue;
        }
        if (!frame.in_single_quote && !frame.in_double_quote) {
            if (frame.at_command_position && MatchesPosixKeywordAt(segment, cursor, QLatin1StringView("case"))) {
                ++frame.case_depth;
                frame.just_opened_quote = false;
                frame.at_command_position = false;
                frame.at_word_start = false;
                expanded.append(QStringLiteral("case"));
                cursor += 4;
                continue;
            }
            if (frame.case_depth > 0 && frame.at_command_position
                && MatchesPosixKeywordAt(segment, cursor, QLatin1StringView("esac"))) {
                --frame.case_depth;
                frame.just_opened_quote = false;
                frame.at_command_position = false;
                frame.at_word_start = false;
                expanded.append(QStringLiteral("esac"));
                cursor += 4;
                continue;
            }
            if (frame.at_command_position) {
                constexpr std::array<QLatin1StringView, 4> kCommandIntroKeywords = {
                    QLatin1StringView("then"),
                    QLatin1StringView("else"),
                    QLatin1StringView("elif"),
                    QLatin1StringView("do"),
                };
                bool matched_intro = false;
                for (const QLatin1StringView keyword : kCommandIntroKeywords) {
                    if (MatchesPosixKeywordAt(segment, cursor, keyword)) {
                        expanded.append(keyword);
                        cursor += keyword.size();
                        frame.just_opened_quote = false;
                        frame.at_command_position = true;
                        frame.at_word_start = false;
                        matched_intro = true;
                        break;
                    }
                }
                if (matched_intro) {
                    continue;
                }
            }
            if (frame.kind == PosixQuoteFrame::Kind::kDollarParen) {
                if (current == QLatin1Char('(')) {
                    ++frame.paren_depth;
                    frame.just_opened_quote = false;
                    frame.at_command_position = true;
                    frame.at_word_start = true;
                    expanded.append(current);
                    ++cursor;
                    continue;
                }
                if (current == QLatin1Char(')')) {
                    if (frame.paren_depth > 0) {
                        --frame.paren_depth;
                        frame.just_opened_quote = false;
                        frame.at_command_position = true;
                        frame.at_word_start = true;
                    } else if (frame.case_depth > 0) {
                        // Case pattern terminator `pattern)` inside `case ... esac`
                        // does not close the enclosing `$(...)`.
                        frame.just_opened_quote = false;
                        frame.at_command_position = true;
                        frame.at_word_start = true;
                    } else {
                        quote_stack.pop_back();
                        quote_stack.back().just_opened_quote = false;
                        quote_stack.back().at_command_position = false;
                        quote_stack.back().at_word_start = false;
                    }
                    expanded.append(current);
                    ++cursor;
                    continue;
                }
            }
        }
        if (current == QLatin1Char('\'') && !frame.in_double_quote
            && !(frame.kind == PosixQuoteFrame::Kind::kDollarBrace && frame.parent_in_double_quote)) {
            frame.in_single_quote = !frame.in_single_quote;
            frame.just_opened_quote = frame.in_single_quote;
            frame.at_command_position = false;
            frame.at_word_start = false;
            expanded.append(current);
            ++cursor;
            continue;
        }
        if (current == QLatin1Char('"') && !frame.in_single_quote) {
            frame.in_double_quote = !frame.in_double_quote;
            frame.just_opened_quote = frame.in_double_quote;
            frame.at_command_position = false;
            frame.at_word_start = false;
            expanded.append(current);
            ++cursor;
            continue;
        }

        if (!frame.in_single_quote && !frame.in_double_quote) {
            if (current == QLatin1Char(';') || current == QLatin1Char('&')
                || current == QLatin1Char('|') || current == QLatin1Char('\n')
                || current == QLatin1Char('(') || current == QLatin1Char(')')) {
                frame.at_command_position = true;
                frame.at_word_start = true;
            } else if (current.isSpace() || current == QLatin1Char('<') || current == QLatin1Char('>')) {
                frame.at_word_start = true;
            } else {
                frame.at_command_position = false;
                frame.at_word_start = false;
            }
        }
        frame.just_opened_quote = false;
        expanded.append(current);
        ++cursor;
    }

    return expanded;
}
#endif

// Expands macros inside a Windows `cmd.exe` command template (or unquoted
// plain text when `shell_quote` is false).
[[nodiscard]] QString ExpandWindowsOrPlainTemplate(
    QStringView template_view,
    const std::array<QString, 6>& macro_values,
    bool shell_quote)
{
    const qsizetype length = template_view.size();

    QString expanded;
    expanded.reserve(length + 32);

    bool in_double_quote = false;
    bool just_opened_quote = false;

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
                if (!shell_quote) {
                    expanded.append(raw_value);
                    cursor = next_cursor;
                    just_opened_quote = false;
                    continue;
                }

                const bool has_next = (next_cursor < length);
                if (in_double_quote && just_opened_quote && has_next
                    && template_view.at(next_cursor) == QLatin1Char('"')) {
                    expanded.chop(1);
                    expanded.append(QuoteWindowsShellArgument(raw_value));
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
                expanded.append(QuoteWindowsShellArgument(raw_value));
                cursor = next_cursor;
                just_opened_quote = false;
                continue;
            }
        }

        if (shell_quote && current == QLatin1Char('"')) {
            in_double_quote = !in_double_quote;
            just_opened_quote = in_double_quote;
            expanded.append(current);
            ++cursor;
            continue;
        }
        just_opened_quote = false;

        expanded.append(current);
        ++cursor;
    }

    return expanded;
}

// Builds the 6-element macro value table from input paths.
[[nodiscard]] std::array<QString, 6> BuildMacroValues(
    const QString& project_file,
    const QString& export_file,
    const QString& cli_binary)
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

    return {
        project_file,
        project_dir,
        project_name,
        export_file,
        export_dir,
        cli_binary,
    };
}

} // namespace

namespace ExternalCommand {

QString expandMacros(
    const QString& command_template,
    const QString& project_file,
    const QString& export_file,
    const QString& cli_binary,
    bool shell_quote)
{
    const std::array<QString, 6> macro_values = BuildMacroValues(project_file, export_file, cli_binary);
    const QStringView template_view(command_template);
#ifndef Q_OS_WIN
    if (shell_quote) {
        return ExpandPosixSegment(template_view, macro_values, /*backtick_depth=*/0);
    }
#endif
    return ExpandWindowsOrPlainTemplate(template_view, macro_values, shell_quote);
}

QString expandMacrosForWindows(
    const QString& command_template,
    const QString& project_file,
    const QString& export_file,
    const QString& cli_binary,
    bool shell_quote)
{
    const std::array<QString, 6> macro_values = BuildMacroValues(project_file, export_file, cli_binary);
    return ExpandWindowsOrPlainTemplate(QStringView(command_template), macro_values, shell_quote);
}

QString buildWindowsCmdNativeArguments(const QString& expanded_command)
{
    return QStringLiteral("/S /C \"") + expanded_command + QLatin1Char('"');
}

} // namespace ExternalCommand
