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

// Desktop GUI executable entrypoint (vchar64 target).
//
// Initializes embedded Qt resources (resources.qrc, including :/i18n .qm translations),
// configures macOS Finder file-open event routing via VChar64Application, restores the
// persisted window layout, and opens either the CLI project path or the default C64
// Upper/Graphics document.

#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QIcon>
#include <QLatin1String>
#include <QLibraryInfo>
#include <QLocale>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTranslator>
#include <Qt>

#include "mainwindow.h"
#include "preferences.h"
#include "preview/vicemonitorpreview.h"
#include "serverpreview.h"
#include "vchar64application.h"

int main(int argc, char* argv[])
{
    // Initialize resources explicitly so embedded assets and translations load
    // reliably even when helper targets are linked as static archives.
    Q_INIT_RESOURCE(resources);

    VChar64Application app(argc, argv);

    // Load system Qt and application translations for the active locale.
    QTranslator qt_translator;
    if (qt_translator.load(
            QLocale::system(),
            QStringLiteral("qt"),
            QStringLiteral("_"),
            QLibraryInfo::path(QLibraryInfo::TranslationsPath))) {
        app.installTranslator(&qt_translator);
    }

    QTranslator app_translator;
    if (app_translator.load(
            QLocale::system(),
            QStringLiteral("vchar64"),
            QStringLiteral("_"),
            QStringLiteral(":/i18n"))) {
        app.installTranslator(&app_translator);
    }

    // Configure application identity before reading QSettings or building UI state.
    app.setOrganizationDomain(QLatin1String("retro.moe"));
    app.setApplicationName(QLatin1String("VChar64"));
    QCoreApplication::setApplicationVersion(QStringLiteral(VCHAR64_VERSION));
    app.setApplicationDisplayName(QLatin1String("VChar64"));

#ifdef Q_OS_MACOS
    app.setAttribute(Qt::AA_DontShowIconsInMenus);
#endif

    QApplication::setWindowIcon(QIcon(":/res/logo512.png"));

    MainWindow* main_window = MainWindow::getInstance();

    // Call readSettings() outside the constructor to avoid recursion when docks are floating.
    main_window->readSettings();

    // Connect Finder file-open routing before showing the window so early macOS
    // QEvent::FileOpen arrivals during startup are never dropped.
    bool opened_external_file = false;
    QObject::connect(
        &app,
        &VChar64Application::fileOpenRequest,
        main_window,
        [main_window, &opened_external_file](const QString& file_path) {
            if (main_window->openFile(file_path)) {
                opened_external_file = true;
            }
        });

    if (main_window->shouldStartMaximized()) {
        main_window->showMaximized();
    } else {
        main_window->show();
    }

    const QStringList pending_open_files = app.takePendingOpenFiles();
    for (const QString& pending_path : pending_open_files) {
        if (main_window->openFile(pending_path)) {
            opened_external_file = true;
        }
    }

    const QStringList cli_arguments = QCoreApplication::arguments().mid(1);
    for (const QString& file_path : cli_arguments) {
        if (QFile::exists(file_path)) {
            if (main_window->openFile(file_path)) {
                opened_external_file = true;
            }
        } else {
            qDebug() << "Invalid VChar project file: " << file_path;
        }
    }

    if (!opened_external_file) {
        main_window->openDefaultDocument();
    }

    const int exit_code = app.exec();

    // Tear down process-wide QObject singletons before ~VChar64Application().
    MainWindow::deleteInstance();
    ViceMonitorPreview::deleteInstance();
    ServerPreview::deleteInstance();
    Preferences::deleteInstance();

    return exit_code;
}
