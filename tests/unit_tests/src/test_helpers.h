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

#ifndef VCHAR64_TESTS_UNIT_TESTS_SRC_TEST_HELPERS_H_
#define VCHAR64_TESTS_UNIT_TESTS_SRC_TEST_HELPERS_H_

// Shared headless unit test helpers for file I/O, repository path resolution,
// and host C17 compiler syntax validation.

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QtTest>

namespace vchar64::test {

// Reads an entire file into memory, returning an empty QByteArray if opening fails.
[[nodiscard]] inline QByteArray ReadWholeFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return { };
    }
    return file.readAll();
}

// Resolves a repository-relative path against the CMake-injected SOURCE_DIR macro.
[[nodiscard]] inline QString SourcePath(const QString& relative_path)
{
    return QDir(QStringLiteral(SOURCE_DIR)).filePath(relative_path);
}

// Locates a host C17 compiler on PATH, returning an empty string if none is installed.
[[nodiscard]] inline QString FindC17Compiler()
{
#ifdef Q_OS_WIN
    for (const QString& candidate : {
             QStringLiteral("cl"),
             QStringLiteral("clang"),
             QStringLiteral("gcc"),
             QStringLiteral("cc") }) {
#else
    for (const QString& candidate : {
             QStringLiteral("cc"),
             QStringLiteral("clang"),
             QStringLiteral("gcc") }) {
#endif
        const QString found = QStandardPaths::findExecutable(candidate);
        if (!found.isEmpty()) {
            return found;
        }
    }
    return { };
}

// Runs strict ISO C17 syntax validation on every file in `file_paths` in a single
// compiler invocation when `compiler` is available.
inline void VerifyC17SyntaxWithHostCompiler(const QString& compiler, const QStringList& file_paths)
{
    if (file_paths.isEmpty()) {
        return;
    }
    if (compiler.isEmpty()) {
#ifndef Q_OS_WIN
        if (qEnvironmentVariableIsSet("CI")) {
            QFAIL("No host C17 compiler (cc/clang/gcc) found on PATH in Unix CI environment");
        }
#endif
        qWarning("Skipping C17 syntax validation: no host C17 compiler found on PATH");
        return;
    }

    const bool is_msvc = QFileInfo(compiler).baseName().compare(QStringLiteral("cl"), Qt::CaseInsensitive) == 0;
    QStringList arguments = is_msvc
        ? QStringList {
              QStringLiteral("/nologo"),
              QStringLiteral("/Zs"),
              QStringLiteral("/std:c17"),
              QStringLiteral("/W4"),
              QStringLiteral("/WX"),
              QStringLiteral("/TC"),
          }
        : QStringList {
              QStringLiteral("-std=c17"),
              QStringLiteral("-Wall"),
              QStringLiteral("-Wextra"),
              QStringLiteral("-Wpedantic"),
              QStringLiteral("-Werror"),
              QStringLiteral("-xc"),
              QStringLiteral("-fsyntax-only"),
          };
    arguments.append(file_paths);

    QProcess process;
    process.start(compiler, arguments);
    if (!process.waitForStarted(30000)) {
        const QString error_detail = QStringLiteral("Failed to start C17 compiler '%1': %2")
                                         .arg(compiler, process.errorString());
        QFAIL(qPrintable(error_detail));
    }
    process.closeWriteChannel();
    if (!process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished(3000);
        const QString error_detail = QStringLiteral("C17 compiler '%1' syntax check timed out (error=%2, stderr=%3)")
                                         .arg(
                                             compiler,
                                             process.errorString(),
                                             QString::fromUtf8(process.readAllStandardError()));
        QFAIL(qPrintable(error_detail));
    }
    const QString diagnostics = QString::fromUtf8(process.readAllStandardError())
        + QString::fromUtf8(process.readAllStandardOutput());
    QVERIFY2(
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
        qPrintable(diagnostics));
}

// Single-file overload of VerifyC17SyntaxWithHostCompiler().
inline void VerifyC17SyntaxWithHostCompiler(const QString& compiler, const QString& file_path)
{
    VerifyC17SyntaxWithHostCompiler(compiler, QStringList { file_path });
}

} // namespace vchar64::test

#endif // VCHAR64_TESTS_UNIT_TESTS_SRC_TEST_HELPERS_H_
