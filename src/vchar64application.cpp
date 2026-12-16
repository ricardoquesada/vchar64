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

// QApplication subclass intercepting macOS Finder QEvent::FileOpen events.

#include "vchar64application.h"

#include <QApplication>
#include <QEvent>
#include <QFileOpenEvent>
#include <QMetaMethod>
#include <QString>
#include <QStringList>

VChar64Application::VChar64Application(int& argc, char** argv)
    : QApplication(argc, argv)
{
}

QStringList VChar64Application::takePendingOpenFiles()
{
    QStringList pending;
    pending.swap(_pendingOpenFiles);
    return pending;
}

bool VChar64Application::event(QEvent* event)
{
    // On macOS, double-clicking a .vchar64proj or .ctm file in Finder dispatches an
    // AppleEvent translated by Qt into QEvent::FileOpen rather than argv[1]. Queue
    // early startup arrivals until MainWindow connects to fileOpenRequest().
    switch (event->type()) {
    case QEvent::FileOpen: {
        const QString file_path = static_cast<QFileOpenEvent*>(event)->file();
        if (!file_path.isEmpty()) {
            const QMetaMethod signal = QMetaMethod::fromSignal(&VChar64Application::fileOpenRequest);
            if (isSignalConnected(signal)) {
                emit fileOpenRequest(file_path);
            } else {
                _pendingOpenFiles.append(file_path);
            }
        }
        return true;
    }
    default:
        return QApplication::event(event);
    }
}
