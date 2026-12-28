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

#ifndef VCHAR64_EXTERNALCOMMAND_H_
#define VCHAR64_EXTERNALCOMMAND_H_

// Configuration and single-pass shell-safe macro expansion for External Build
// and Run Commands (`F5`).

#include <QString>

// Persisted external command specification (`F5` Build & Run integration).
struct ExternalCommandConfig {
    QString name;
    QString commandLine;
    QString workingDirectory;
    bool saveBeforeRun = true;
    bool exportBeforeRun = true;
};

namespace ExternalCommand {

// Expands `%projectfile`, `%projectdir`, `%projectname`, `%exportfile`,
// `%exportdir`, and `%clibin` in a single left-to-right scan. When
// `shellQuote` is true, shell-quotes each expanded value safely for the host
// command shell.
[[nodiscard]] QString expandMacros(
    const QString& commandTemplate,
    const QString& projectFile,
    const QString& exportFile,
    const QString& cliBinary,
    bool shellQuote = false);

// Expands macros using explicit Windows `cmd.exe` quoting rules regardless of
// host OS (shared by Windows runtime execution and cross-platform unit tests).
// When `shellQuote` is true (default), escapes each expanded value for
// `cmd.exe` double-quoted and unquoted contexts.
[[nodiscard]] QString expandMacrosForWindows(
    const QString& commandTemplate,
    const QString& projectFile,
    const QString& exportFile,
    const QString& cliBinary,
    bool shellQuote = true);

// Formats raw Windows `cmd.exe` native arguments (`/S /C "<expandedCommand>"`)
// for `QProcess::setNativeArguments()`, avoiding MSVCRT `\"` re-quoting.
[[nodiscard]] QString buildWindowsCmdNativeArguments(const QString& expandedCommand);

} // namespace ExternalCommand

#endif // VCHAR64_EXTERNALCOMMAND_H_
