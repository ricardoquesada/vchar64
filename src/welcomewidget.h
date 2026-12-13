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

/**
 * @file welcomewidget.h
 * @brief Empty-state welcome surface shown in the central area when no project is open.
 */

#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QListWidget;
class QListWidgetItem;
QT_END_NAMESPACE

/**
 * @brief Centered start screen offering New, Open, Import Image, Import Font, and Recent Files.
 *
 * Displayed inside the central `QStackedWidget` whenever `MainWindow` has zero open
 * documents, and hidden automatically as soon as any document tab is opened.
 */
class WelcomeWidget : public QWidget {
    Q_OBJECT

public:
    explicit WelcomeWidget(QWidget* parent = nullptr);

    /** @brief Replaces the clickable recent-files list with `filePaths`. */
    void setRecentFiles(const QStringList& filePaths);

signals:
    void newEmptyProjectRequested();
    void newUppercaseProjectRequested();
    void newLowercaseProjectRequested();
    void openFileRequested();
    void importImageRequested();
    void importFontRequested();
    void recentFileSelected(const QString& filePath);

private slots:
    void onRecentItemActivated(QListWidgetItem* item);

private:
    QLabel* _recentHeader = nullptr;
    QListWidget* _recentList = nullptr;
};
