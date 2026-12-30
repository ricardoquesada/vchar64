/****************************************************************************
Copyright 2015 Ricardo Quesada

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

#ifndef VCHAR64_VCHAR64APPLICATION_H_
#define VCHAR64_VCHAR64APPLICATION_H_

#include <QApplication>
#include <QEvent>
#include <QString>
#include <QStringList>

// Application subclass that captures macOS `QEvent::FileOpen` requests arriving
// before the main window connects `fileOpenRequest`.
class VChar64Application : public QApplication {
    Q_OBJECT

public:
    explicit VChar64Application(int& argc, char** argv);

    // Drains macOS Finder file-open paths queued before `fileOpenRequest` was
    // connected.
    [[nodiscard]] QStringList takePendingOpenFiles();

signals:
    void fileOpenRequest(const QString& file);

protected:
    bool event(QEvent* event) override;

private:
    QStringList _pendingOpenFiles;
};

#endif // VCHAR64_VCHAR64APPLICATION_H_
