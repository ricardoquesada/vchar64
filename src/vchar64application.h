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

#pragma once

#include <QApplication>
#include <QStringList>

class VChar64Application : public QApplication {
    Q_OBJECT

public:
    explicit VChar64Application(int& argc, char** argv);

    /** @brief Drains macOS Finder file-open paths queued before `fileOpenRequest` was connected. */
    [[nodiscard]] QStringList takePendingOpenFiles();

protected:
    bool event(QEvent* event) override;

signals:
    void fileOpenRequest(const QString& file);

private:
    QStringList _pendingOpenFiles;
};
