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

#ifndef VCHAR64_EXTERNALCOMMANDDIALOG_H_
#define VCHAR64_EXTERNALCOMMANDDIALOG_H_

#include <QDialog>
#include <QString>
#include <QtGlobal>
#ifdef Q_OS_WIN
#include <QList>
#include <QPointer>
#endif

class QCloseEvent;
class QLabel;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QWidget;

// Non-modal live output dialog that owns an asynchronous QProcess for
// MainWindow::runExternalCommand(). Keeps the GUI responsive for long-running
// builds or emulators (such as VICE) and cleanly terminates/kills the entire
// child process tree when requested or when closed while still running.
class ExternalCommandOutputDialog final : public QDialog {
    Q_OBJECT

public:
    ExternalCommandOutputDialog(
        const QString& commandLabel,
        const QString& expandedCommand,
        const QString& workingDirectory,
        QWidget* parent = nullptr);
    ~ExternalCommandOutputDialog() override;

    void reject() override;

signals:
    void statusSummaryChanged(const QString& summary);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void startProcess();
    void appendOutput(const QString& chunk);
    [[nodiscard]] bool isProcessTreeAlive() const;
    // Signals or kills the spawned process tree. When `forceKill` is true,
    // sends SIGKILL / `taskkill /F`; when `synchronous` is true (shutdown path
    // on Windows), waits up to a bounded deadline for `taskkill` to finish
    // instead of dispatching asynchronously.
    void terminateProcessTree(bool forceKill, bool synchronous = false);
#ifdef Q_OS_WIN
    void cleanupAsyncTaskkillProcesses();
#endif
    [[nodiscard]] bool stopRunningProcess();

    QString _commandLabel;
    QString _expandedCommand;
    QProcess* _process = nullptr;
#ifdef Q_OS_WIN
    QList<QPointer<QProcess>> _taskkillProcesses;
#endif
    QLabel* _statusLabel = nullptr;
    QPlainTextEdit* _outputView = nullptr;
    QPushButton* _terminateButton = nullptr;
    QPushButton* _closeButton = nullptr;
    qint64 _processGroupId = 0;
    bool _terminatedByUser = false;
    bool _hasReceivedOutput = false;
    bool _closing = false;
};

#endif // VCHAR64_EXTERNALCOMMANDDIALOG_H_
