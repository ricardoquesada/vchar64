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

#include "externalcommandsdialog.h"

#include <array>
#include <cstddef>

#include <QChar>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QLineEdit>
#include <QString>
#include <QStringView>
#include <QVBoxLayout>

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
#endif

} // namespace

ExternalCommandsDialog::ExternalCommandsDialog(const ExternalCommandConfig& initial, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("External Build / Run Command (F5)"));
    resize(560, 260);

    QVBoxLayout* const root = new QVBoxLayout(this);
    QFormLayout* const form = new QFormLayout();

    _nameEdit = new QLineEdit(initial.name, this);
    _nameEdit->setPlaceholderText(tr("Build & Run in VICE"));

    _commandEdit = new QLineEdit(initial.commandLine, this);
    _commandEdit->setPlaceholderText(QStringLiteral("make run"));

    _workDirEdit = new QLineEdit(initial.workingDirectory, this);
    _workDirEdit->setPlaceholderText(QStringLiteral("%projectdir"));

    _saveBeforeCheck = new QCheckBox(tr("Save project before running"), this);
    _saveBeforeCheck->setChecked(initial.saveBeforeRun);

    _exportBeforeCheck = new QCheckBox(tr("Run quick export before running"), this);
    _exportBeforeCheck->setChecked(initial.exportBeforeRun);

    form->addRow(tr("Label:"), _nameEdit);
    form->addRow(tr("Command:"), _commandEdit);
    form->addRow(tr("Working Dir:"), _workDirEdit);
    form->addRow(QString(), _saveBeforeCheck);
    form->addRow(QString(), _exportBeforeCheck);
    root->addLayout(form);

    QLabel* const help_label = new QLabel(
        tr("Available macros: %projectfile, %projectdir, %projectname, %exportfile, %exportdir, %clibin"),
        this);
    help_label->setWordWrap(true);
    root->addWidget(help_label);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

ExternalCommandConfig ExternalCommandsDialog::commandConfig() const
{
    ExternalCommandConfig config;
    config.name = _nameEdit->text().trimmed();
    config.commandLine = _commandEdit->text().trimmed();
    config.workingDirectory = _workDirEdit->text().trimmed();
    config.saveBeforeRun = _saveBeforeCheck->isChecked();
    config.exportBeforeRun = _exportBeforeCheck->isChecked();
    return config;
}

QString ExternalCommandsDialog::expandMacros(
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

    bool in_double_quote = false;
    bool in_single_quote = false;
    bool just_opened_quote = false;

    qsizetype pos = 0;
    while (pos < length) {
        const QChar current = template_view.at(pos);

        if (current == QLatin1Char('%')) {
            qsizetype matched_len = 0;
            size_t matched_index = 0U;
            const QStringView remaining = template_view.mid(pos);
            for (size_t i = 0U; i < kMacroTokens.size(); ++i) {
                if (remaining.startsWith(kMacroTokens[i])) {
                    matched_len = kMacroTokens[i].size();
                    matched_index = i;
                    break;
                }
            }

            if (matched_len > 0) {
                const QString& raw_value = macro_values[matched_index];
                const qsizetype next_pos = pos + matched_len;
                const bool has_next = (next_pos < length);

                if (!shell_quote) {
                    expanded.append(raw_value);
                    pos = next_pos;
                    just_opened_quote = false;
                    continue;
                }

#ifdef Q_OS_WIN
                if (in_double_quote && just_opened_quote && has_next
                    && template_view.at(next_pos) == QLatin1Char('"')) {
                    expanded.chop(1);
                    expanded.append(QuoteShellArgument(raw_value));
                    pos = next_pos + 1;
                    in_double_quote = false;
                    just_opened_quote = false;
                    continue;
                }
                if (in_double_quote) {
                    const bool followed_by_closing_quote = has_next
                        && template_view.at(next_pos) == QLatin1Char('"');
                    AppendWindowsInsideDoubleQuotes(expanded, raw_value, followed_by_closing_quote);
                    pos = next_pos;
                    just_opened_quote = false;
                    continue;
                }
                expanded.append(QuoteShellArgument(raw_value));
                pos = next_pos;
                just_opened_quote = false;
                continue;
#else
                if (in_single_quote) {
                    if (just_opened_quote && has_next
                        && template_view.at(next_pos) == QLatin1Char('\'')) {
                        expanded.chop(1);
                        expanded.append(QuoteShellArgument(raw_value));
                        pos = next_pos + 1;
                        in_single_quote = false;
                        just_opened_quote = false;
                    } else {
                        expanded.append(EscapeInsideSingleQuotes(raw_value));
                        pos = next_pos;
                        just_opened_quote = false;
                    }
                    continue;
                }
                if (in_double_quote) {
                    if (just_opened_quote && has_next
                        && template_view.at(next_pos) == QLatin1Char('"')) {
                        expanded.chop(1);
                        expanded.append(QuoteShellArgument(raw_value));
                        pos = next_pos + 1;
                        in_double_quote = false;
                        just_opened_quote = false;
                        continue;
                    }
                    if (just_opened_quote) {
                        expanded.chop(1);
                    } else {
                        expanded.append(QLatin1Char('"'));
                    }
                    expanded.append(QuoteShellArgument(raw_value));
                    if (has_next && template_view.at(next_pos) == QLatin1Char('"')) {
                        pos = next_pos + 1;
                        in_double_quote = false;
                        just_opened_quote = false;
                    } else {
                        expanded.append(QLatin1Char('"'));
                        pos = next_pos;
                        just_opened_quote = true;
                    }
                    continue;
                }
                expanded.append(QuoteShellArgument(raw_value));
                pos = next_pos;
                just_opened_quote = false;
                continue;
#endif
            }
        }

        if (shell_quote) {
#ifndef Q_OS_WIN
            if (current == QLatin1Char('\\') && !in_single_quote && pos + 1 < length) {
                expanded.append(current);
                expanded.append(template_view.at(pos + 1));
                pos += 2;
                just_opened_quote = false;
                continue;
            }
            if (current == QLatin1Char('\'') && !in_double_quote) {
                in_single_quote = !in_single_quote;
                just_opened_quote = in_single_quote;
                expanded.append(current);
                ++pos;
                continue;
            }
#endif
            if (current == QLatin1Char('"') && !in_single_quote) {
                in_double_quote = !in_double_quote;
                just_opened_quote = in_double_quote;
                expanded.append(current);
                ++pos;
                continue;
            }
        }

        expanded.append(current);
        just_opened_quote = false;
        ++pos;
    }

    return expanded;
}
