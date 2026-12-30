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

#include "externalcommanddialog.h"

#ifdef Q_OS_WIN
#include <utility>
#else
#include <csignal>
#include <unistd.h>
#endif

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QStringList>
#include <QTextCursor>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

#include "externalcommand.h"

namespace {

constexpr int kMaxOutputLogBlocks = 10000;
constexpr int kGracefulTerminateDelayMs = 2000;
constexpr int kShutdownWaitMs = 300;
#ifdef Q_OS_WIN
constexpr int kTaskkillForceKillWaitMs = 100;
#else
constexpr int kProcessGroupGracePollSteps = 5;
constexpr int kProcessGroupGracePollStepMs = 20;
#endif

} // namespace

ExternalCommandOutputDialog::ExternalCommandOutputDialog(
    const QString& command_label,
    const QString& expanded_command,
    const QString& working_directory,
    QWidget* parent)
    : QDialog(parent)
    , _commandLabel(command_label)
    , _expandedCommand(expanded_command)
{
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(QCoreApplication::translate("MainWindow", "%1 (Running...)").arg(_commandLabel));
    resize(640, 360);

    auto* const output_layout = new QVBoxLayout(this);
    auto* const command_display = new QLabel(QStringLiteral("$ ") + expanded_command, this);
    command_display->setTextFormat(Qt::PlainText);
    command_display->setWordWrap(true);
    command_display->setTextInteractionFlags(Qt::TextSelectableByMouse);
    output_layout->addWidget(command_display);

    _statusLabel = new QLabel(QCoreApplication::translate("MainWindow", "Running..."), this);
    output_layout->addWidget(_statusLabel);

    _outputView = new QPlainTextEdit(this);
    _outputView->setReadOnly(true);
    _outputView->setMaximumBlockCount(kMaxOutputLogBlocks);
    output_layout->addWidget(_outputView, 1);

    auto* const buttons = new QDialogButtonBox(this);
    _terminateButton = buttons->addButton(
        QCoreApplication::translate("MainWindow", "Terminate"),
        QDialogButtonBox::ActionRole);
    _closeButton = buttons->addButton(QDialogButtonBox::Close);
    output_layout->addWidget(buttons);

    _process = new QProcess(this);
    _process->setProcessChannelMode(QProcess::MergedChannels);
    if (!working_directory.trimmed().isEmpty()) {
        _process->setWorkingDirectory(working_directory);
    }

    connect(_process, &QProcess::started, this, [this]() {
        const qint64 pid = _process->processId();
        if (pid > 0) {
            _processGroupId = pid;
        }
    });
    connect(_process, &QProcess::readyReadStandardOutput, this, [this]() {
        appendOutput(QString::fromLocal8Bit(_process->readAllStandardOutput()));
    });
    connect(_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) {
            return;
        }
        _terminateButton->setEnabled(false);
        const QString failure_summary = QCoreApplication::translate("MainWindow", "%1 failed to start")
                                            .arg(_commandLabel);
        setWindowTitle(failure_summary);
        _statusLabel->setText(failure_summary);
        appendOutput(QCoreApplication::translate("MainWindow", "Failed to start command: %1\n")
                .arg(_process->errorString()));
        emit statusSummaryChanged(failure_summary);
    });
    connect(_process, &QProcess::finished, this, [this](int exit_code, QProcess::ExitStatus exit_status) {
        appendOutput(QString::fromLocal8Bit(_process->readAllStandardOutput()));
        _terminateButton->setEnabled(false);

        QString summary;
        if (_terminatedByUser) {
            summary = QCoreApplication::translate("MainWindow", "%1 terminated").arg(_commandLabel);
        } else if (exit_status == QProcess::CrashExit) {
            summary = QCoreApplication::translate("MainWindow", "%1 crashed (exit code %2)")
                          .arg(_commandLabel)
                          .arg(exit_code);
        } else {
            summary = QCoreApplication::translate("MainWindow", "%1 finished (exit code %2)")
                          .arg(_commandLabel)
                          .arg(exit_code);
        }

        setWindowTitle(summary);
        _statusLabel->setText(summary);
        if (!_hasReceivedOutput) {
            _outputView->setPlainText(QCoreApplication::translate("MainWindow", "(no output)"));
        }
#ifdef Q_OS_WIN
        _processGroupId = 0;
#else
        if (!_terminatedByUser
            || (_processGroupId > 0 && ::kill(static_cast<pid_t>(-_processGroupId), 0) != 0)) {
            _processGroupId = 0;
        }
#endif
        emit statusSummaryChanged(summary);
    });

    connect(_terminateButton, &QPushButton::clicked, this, [this]() {
        if (!isProcessTreeAlive()) {
            return;
        }
        _terminatedByUser = true;
        _terminateButton->setEnabled(false);
        _statusLabel->setText(QCoreApplication::translate("MainWindow", "Terminating..."));
        terminateProcessTree(/*forceKill=*/false);
        QTimer::singleShot(kGracefulTerminateDelayMs, this, [this]() {
            if (isProcessTreeAlive()) {
                terminateProcessTree(/*forceKill=*/true);
            }
            _processGroupId = 0;
        });
    });
    connect(_closeButton, &QPushButton::clicked, this, &QWidget::close);

    // Defer process launch to the next event-loop tick so callers can connect
    // `statusSummaryChanged` before immediate `FailedToStart` errors fire.
    QTimer::singleShot(0, this, &ExternalCommandOutputDialog::startProcess);
}

ExternalCommandOutputDialog::~ExternalCommandOutputDialog()
{
    _closing = true;
    static_cast<void>(stopRunningProcess());
#ifdef Q_OS_WIN
    cleanupAsyncTaskkillProcesses();
#endif
}

void ExternalCommandOutputDialog::reject()
{
    close();
}

void ExternalCommandOutputDialog::closeEvent(QCloseEvent* event)
{
    _closing = true;
    if (stopRunningProcess()) {
        emit statusSummaryChanged(
            QCoreApplication::translate("MainWindow", "%1 terminated").arg(_commandLabel));
    }
    QDialog::closeEvent(event);
}

void ExternalCommandOutputDialog::startProcess()
{
    if (_closing || _process == nullptr || _process->state() != QProcess::NotRunning) {
        return;
    }

#ifdef Q_OS_WIN
    _process->setProgram(QStringLiteral("cmd.exe"));
    _process->setNativeArguments(ExternalCommand::buildWindowsCmdNativeArguments(_expandedCommand));
    _process->start();
#else
    // Place the shell in its own process group so Terminate / close stops
    // the entire child tree (e.g., `make` and `x64sc`), not just `/bin/sh`.
    _process->setChildProcessModifier([]() {
        static_cast<void>(::setpgid(0, 0));
    });
    _process->start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), _expandedCommand });
#endif
    const qint64 started_pid = _process->processId();
    if (started_pid > 0) {
        _processGroupId = started_pid;
    }
}

void ExternalCommandOutputDialog::appendOutput(const QString& chunk)
{
    if (chunk.isEmpty()) {
        return;
    }
    _hasReceivedOutput = true;
    _outputView->moveCursor(QTextCursor::End);
    _outputView->insertPlainText(chunk);
    _outputView->ensureCursorVisible();
}

bool ExternalCommandOutputDialog::isProcessTreeAlive() const
{
    if (_process != nullptr && _process->state() != QProcess::NotRunning) {
        return true;
    }
#ifndef Q_OS_WIN
    if (_processGroupId > 0 && ::kill(static_cast<pid_t>(-_processGroupId), 0) == 0) {
        return true;
    }
#endif
    return false;
}

void ExternalCommandOutputDialog::terminateProcessTree(bool force_kill, bool synchronous)
{
    const qint64 live_pid = (_process != nullptr && _process->state() != QProcess::NotRunning)
        ? _process->processId()
        : 0;
    const qint64 target_pid = (_processGroupId > 0) ? _processGroupId : live_pid;
#ifdef Q_OS_WIN
    const auto fallback_signal_direct = [this, force_kill]() {
        if (_process != nullptr && _process->state() != QProcess::NotRunning) {
            if (force_kill) {
                _process->kill();
            } else {
                _process->terminate();
            }
        }
    };
    if (target_pid > 0) {
        QStringList args = { QStringLiteral("/T"), QStringLiteral("/PID"), QString::number(target_pid) };
        if (force_kill) {
            args.append(QStringLiteral("/F"));
        }
        if (synchronous) {
            QProcess taskkill;
            taskkill.start(QStringLiteral("taskkill"), args);
            if (taskkill.waitForFinished(kShutdownWaitMs)
                && taskkill.exitStatus() == QProcess::NormalExit
                && taskkill.exitCode() == 0) {
                return;
            }
            if (taskkill.state() != QProcess::NotRunning) {
                taskkill.kill();
                taskkill.waitForFinished(kTaskkillForceKillWaitMs);
            }
        } else {
            auto* const taskkill = new QProcess(this);
            _taskkillProcesses.append(QPointer<QProcess>(taskkill));
            connect(
                taskkill,
                &QProcess::finished,
                this,
                [this, taskkill, fallback_signal_direct](int exit_code, QProcess::ExitStatus exit_status) {
                    _taskkillProcesses.removeAll(QPointer<QProcess>(taskkill));
                    if (exit_status != QProcess::NormalExit || exit_code != 0) {
                        fallback_signal_direct();
                    }
                    taskkill->deleteLater();
                });
            connect(
                taskkill,
                &QProcess::errorOccurred,
                this,
                [this, taskkill, fallback_signal_direct](QProcess::ProcessError error) {
                    if (error != QProcess::FailedToStart) {
                        return;
                    }
                    _taskkillProcesses.removeAll(QPointer<QProcess>(taskkill));
                    fallback_signal_direct();
                    taskkill->deleteLater();
                });
            taskkill->start(QStringLiteral("taskkill"), args);
            return;
        }
    }
    fallback_signal_direct();
#else
    Q_UNUSED(synchronous)
    if (target_pid > 0
        && ::kill(static_cast<pid_t>(-target_pid), force_kill ? SIGKILL : SIGTERM) == 0) {
        return;
    }
    if (_process != nullptr && _process->state() != QProcess::NotRunning) {
        if (force_kill) {
            _process->kill();
        } else {
            _process->terminate();
        }
    }
#endif
}

#ifdef Q_OS_WIN
void ExternalCommandOutputDialog::cleanupAsyncTaskkillProcesses()
{
    const QList<QPointer<QProcess>> helpers = std::exchange(_taskkillProcesses, { });
    for (const QPointer<QProcess>& helper : helpers) {
        if (helper.isNull()) {
            continue;
        }
        helper->disconnect(this);
        if (helper->state() != QProcess::NotRunning) {
            if (!helper->waitForFinished(kTaskkillForceKillWaitMs)) {
                helper->kill();
                helper->waitForFinished(kTaskkillForceKillWaitMs);
            }
        }
    }
}
#endif

bool ExternalCommandOutputDialog::stopRunningProcess()
{
#ifdef Q_OS_WIN
    cleanupAsyncTaskkillProcesses();
#endif
    if (!isProcessTreeAlive()) {
        _processGroupId = 0;
        return false;
    }
    _terminatedByUser = true;
    // Disconnect before synchronous shutdown so waitForFinished() cannot
    // invoke lambdas on a closing dialog or tearing-down MainWindow.
    if (_process != nullptr) {
        _process->disconnect(this);
    }
    terminateProcessTree(/*forceKill=*/false, /*synchronous=*/true);
    if (_process != nullptr && _process->state() != QProcess::NotRunning) {
        if (!_process->waitForFinished(kShutdownWaitMs)) {
            terminateProcessTree(/*forceKill=*/true, /*synchronous=*/true);
            _process->waitForFinished(kShutdownWaitMs);
        }
    }
#ifndef Q_OS_WIN
    // Even after `/bin/sh` exits on SIGTERM, a grandchild that trapped SIGTERM
    // may remain alive in the process group; escalate to SIGKILL if it lingers.
    if (_processGroupId > 0 && ::kill(static_cast<pid_t>(-_processGroupId), 0) == 0) {
        for (int step = 0; step < kProcessGroupGracePollSteps; ++step) {
            if (::kill(static_cast<pid_t>(-_processGroupId), 0) != 0) {
                break;
            }
            QThread::msleep(kProcessGroupGracePollStepMs);
        }
        if (::kill(static_cast<pid_t>(-_processGroupId), 0) == 0) {
            terminateProcessTree(/*forceKill=*/true, /*synchronous=*/true);
        }
    }
#endif
    _processGroupId = 0;
    return true;
}
